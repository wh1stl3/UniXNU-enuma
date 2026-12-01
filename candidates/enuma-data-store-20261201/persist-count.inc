/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/fcntl.h>
#include <sys/mount_internal.h>
#include <sys/namei.h>
#include <sys/vnode_internal.h>
#include <uuid/uuid.h>
#include "persist-count.h"

extern unsigned native_ufs_store_mode(void);
extern uuid_string_t bootsessionuuid_string;
struct enuma_pc_result enuma_pc_report;
static const char pc_name[] = "enuma-persist-count";

static int
pc_attributes(vnode_t vp, vfs_context_t ctx, off_t *size)
{
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_uid);
	VATTR_WANTED(&va, va_gid);
	VATTR_WANTED(&va, va_mode);
	VATTR_WANTED(&va, va_nlink);
	VATTR_WANTED(&va, va_data_size);
	int error = vnode_getattr(vp, &va, ctx);
	if (error) return error;
	if (!VATTR_IS_SUPPORTED(&va, va_uid) || !VATTR_IS_SUPPORTED(&va, va_gid) ||
	    !VATTR_IS_SUPPORTED(&va, va_mode) || !VATTR_IS_SUPPORTED(&va, va_nlink) ||
	    !VATTR_IS_SUPPORTED(&va, va_data_size) || va.va_uid != 501 || va.va_gid != 501 ||
	    (va.va_mode & 07777) != 0644 || va.va_nlink != 1) return EINVAL;
	*size = va.va_data_size;
	return 0;
}

static int
pc_open(vnode_t db, const char *name, int mode, vfs_context_t ctx, vnode_t *vp)
{
	struct nameidata nd = {0};
	struct vnode_attr va;
	NDINIT(&nd, LOOKUP, OP_OPEN, USEDVP | NOFOLLOW | NOCROSSMOUNT,
	    UIO_SYSSPACE, CAST_USER_ADDR_T(name), ctx);
	nd.ni_dvp = db;
	VATTR_INIT(&va);
	if (mode & O_CREAT) {
		VATTR_SET(&va, va_mode, 0644);
		VATTR_SET(&va, va_uid, 501);
		VATTR_SET(&va, va_gid, 501);
	}
	int error = vn_open_auth(&nd, &mode, &va, NULLVP);
	if (!error) *vp = nd.ni_vp;
	return error;
}

static int
pc_replace(vnode_t db, const char *name, vnode_t temp, vnode_t old, vfs_context_t ctx)
{
	struct pc_rename_data { struct nameidata from, to; };
	struct pc_rename_data *data = kalloc_type(struct pc_rename_data, Z_WAITOK);
	vnode_t fdvp = NULLVP, fvp = NULLVP, tdvp = NULLVP, tvp = NULLVP;
	NDINIT(&data->from, DELETE, OP_UNLINK, WANTPARENT | NOFOLLOW | USEDVP | NOCROSSMOUNT,
	    UIO_SYSSPACE, CAST_USER_ADDR_T(name), ctx);
	data->from.ni_dvp = db;
	int error = namei(&data->from);
	if (error) goto out;
	fdvp = data->from.ni_dvp;
	fvp = data->from.ni_vp;
	if (fdvp != db || fvp != temp) { error = EINVAL; goto out; }

	NDINIT(&data->to, RENAME, OP_RENAME, WANTPARENT | NOFOLLOW | USEDVP | NOCROSSMOUNT,
	    UIO_SYSSPACE, CAST_USER_ADDR_T(pc_name), ctx);
	data->to.ni_dvp = db;
	error = namei(&data->to);
	if (error) goto out;
	tdvp = data->to.ni_dvp;
	tvp = data->to.ni_vp;
	if (tdvp != db || tvp != old) { error = EINVAL; goto out; }

	int batched = vnode_compound_rename_available(fdvp);
	if (!batched) {
		error = vn_authorize_rename(fdvp, fvp, &data->from.ni_cnd,
		    tdvp, tvp, &data->to.ni_cnd, ctx, NULL);
		if (error) goto out;
	}
	const char *old_name = fvp->v_name;
	vnode_t old_parent = fvp->v_parent;
	error = vn_rename(fdvp, &fvp, &data->from.ni_cnd, NULL,
	    tdvp, &tvp, &data->to.ni_cnd, NULL, 0, ctx);
	if (!error && fvp &&
	    (batched || (old_name == fvp->v_name && old_parent == fvp->v_parent)))
		vnode_update_identity(fvp, tdvp, data->to.ni_cnd.cn_nameptr,
		    data->to.ni_cnd.cn_namelen, data->to.ni_cnd.cn_hash, VNODE_UPDATE_NAME);
out:
	if (tdvp) {
		nameidone(&data->to);
		if (tvp) vnode_put(tvp);
		vnode_put(tdvp);
	}
	if (fdvp) {
		nameidone(&data->from);
		if (fvp) vnode_put(fvp);
		vnode_put(fdvp);
	}
	kfree_type(struct pc_rename_data, data);
	return error;
}

static int
pc_io(enum uio_rw op, vnode_t vp, char *text, unsigned size, vfs_context_t ctx)
{
	int resid = 0;
	int error = vn_rdwr(op, vp, text, size, 0, UIO_SYSSPACE,
	    0, vfs_context_ucred(ctx), &resid, PROC_NULL);
	return error ? error : resid ? EIO : 0;
}

static void
enuma_persist_count(dev_t expected)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t root = NULLVP, dev = NULLVP, db = NULLVP, old = NULLVP, temp = NULLVP;
	unsigned read = PC_FAIL;
	uint64_t count = 0;
	char text[22], name[sizeof(pc_name) + sizeof(".tmp.") + sizeof(uuid_string_t)];
	off_t size;
	int closed;
	const int rm = FREAD | O_NOFOLLOW | O_NONBLOCK;
	const int wm = FWRITE | O_NOFOLLOW | O_CREAT | O_EXCL;
	int error = EPERM;

	if (native_ufs_store_mode() != 2) goto out;
	error = vnode_lookup("/private/var", VNODE_LOOKUP_NOFOLLOW, &root, ctx);
	if (error) goto out;
	mount_t mp = vnode_mount(root);
	dev = vfs_devvp(mp);
	if (!dev || vnode_specrdev(dev) != expected || vnode_vtype(root) != VDIR ||
	    (vfs_flags(mp) & MNT_RDONLY) || strcmp(vfs_statfs(mp)->f_fstypename, "apfs")) {
		error = EINVAL;
		goto out;
	}
	error = vnode_lookupat("db", VNODE_LOOKUP_NOFOLLOW, &db, ctx, root);
	if (error) goto out;
	if (vnode_mount(db) != mp || vnode_vtype(db) != VDIR) { error = EINVAL; goto out; }

	error = vnode_lookupat(pc_name, VNODE_LOOKUP_NOFOLLOW, &old, ctx, db);
	if (error == ENOENT) {
		read = PC_MISSING;
	} else {
		if (error) goto out;
		if (vnode_mount(old) != mp || vnode_vtype(old) != VREG) { error = EINVAL; goto out; }
		error = pc_attributes(old, ctx, &size);
		if (error) goto out;
		if (size < 2 || size >= sizeof(text)) { error = EINVAL; goto out; }
		vnode_t opened = NULLVP;
		error = pc_open(db, pc_name, rm, ctx, &opened);
		if (error) goto out;
		error = opened == old ? pc_io(UIO_READ, old, text, (unsigned)size, ctx) : EINVAL;
		closed = vn_close(opened, rm, ctx);
		vnode_put(opened);
		if (!error) error = closed;
		if (error) goto out;
		if (!enuma_pc_parse(text, (unsigned)size, &count)) { error = EINVAL; goto out; }
		read = PC_OK;
	}
	if (count == UINT64_MAX) { error = EOVERFLOW; goto out; }
	for (unsigned i = 0; i < 36; ++i) {
		char c = bootsessionuuid_string[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
		    (c >= 'A' && c <= 'F') || c == '-')) { error = EINVAL; goto out; }
	}
	snprintf(name, sizeof(name), "%s.tmp.%.36s", pc_name, bootsessionuuid_string);
	error = pc_open(db, name, wm, ctx, &temp);
	if (error) goto out;
	error = vnode_mount(temp) == mp && vnode_vtype(temp) == VREG ?
	    pc_attributes(temp, ctx, &size) : EINVAL;
	if (!error) {
		unsigned len = snprintf(text, sizeof(text), "%llu\n", (unsigned long long)(count + 1));
		error = pc_io(UIO_WRITE, temp, text, len, ctx);
	}
	if (!error) error = VNOP_FSYNC(temp, MNT_WAIT, ctx);
	closed = vn_close(temp, wm, ctx);
	if (!error) error = closed;
	if (!error) error = pc_replace(db, name, temp, old, ctx);
	if (!error) error = VNOP_FSYNC(db, MNT_WAIT, ctx);
out:
	if (temp) vnode_put(temp);
	if (old) vnode_put(old);
	if (db) vnode_put(db);
	if (dev) vnode_put(dev);
	if (root) vnode_put(root);
	enuma_pc_report.count = count;
	enuma_pc_report.written = error == 0;
	__atomic_store_n(&enuma_pc_report.read, read, __ATOMIC_RELEASE);
	if (error) printf("enuma persist count: rd=%u errno=%d\n", read, error);
}
