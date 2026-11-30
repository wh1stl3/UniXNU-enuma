// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/dirent.h>
#include <sys/fcntl.h>
#include <sys/mount_internal.h>
#include <sys/namei.h>
#include <sys/uio_internal.h>
#include <sys/vnode_internal.h>
#include <kern/kalloc.h>
#include "EnumaDataArkMetadata.h"

#define ARK_BUFFER 4096
#define ARK_SCAN_LIMIT 1024

extern unsigned native_ufs_store_mode(void);

static const char ark_xml[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">"
    "<plist version=\"1.0\"><dict>"
    "<key>-ActivationState</key><string>Activated</string>"
    "<key>-BrickState</key><false/>"
    "<key>-BuildVersion</key><string>21H461</string>"
    "<key>-ProductVersion</key><string>17.7.11</string>"
    "<key>-DataMigrationCompleted</key><true/>"
    "<key>-PreSydroDataMigrationCompleted</key><true/>"
    "</dict></plist>";

static int
ark_dir(vnode_t parent, const char *name, mount_t mp, vfs_context_t ctx,
    vnode_t *out)
{
    *out = NULLVP;
    int error = vnode_lookupat(name, VNODE_LOOKUP_NOFOLLOW, out, ctx, parent);
    if (!error && (vnode_mount(*out) != mp || vnode_vtype(*out) != VDIR)) {
        error = EINVAL;
        vnode_put(*out);
        *out = NULLVP;
    }
    return error;
}

static int
ark_check_attrs(vnode_t vp, unsigned mode, vfs_context_t ctx)
{
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_gid);
    VATTR_WANTED(&va, va_mode);
    int error = vnode_getattr(vp, &va, ctx);
    if (error) return error;
    if (!VATTR_IS_SUPPORTED(&va, va_uid) || !VATTR_IS_SUPPORTED(&va, va_gid) ||
        !VATTR_IS_SUPPORTED(&va, va_mode)) return ENOTSUP;
    return va.va_uid == 501 && va.va_gid == 501 &&
        (va.va_mode & 07777) == mode ? 0 : EINVAL;
}

static int
ark_uuid(const char *name, size_t length)
{
    if (length != 36) return 0;
    for (size_t i = 0; i < length; ++i) {
        char c = name[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return 0;
        } else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
            (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

static int
ark_metadata(vnode_t dir, mount_t mp, vfs_context_t ctx, char *buf, int *match)
{
    vnode_t vp = NULLVP;
    struct vnode_attr va;
    int error, resid = 0;
    *match = 0;
    error = vnode_lookupat(".com.apple.mobile_container_manager.metadata.plist",
        VNODE_LOOKUP_NOFOLLOW, &vp, ctx, dir);
    if (error) return error;
    if (vnode_mount(vp) != mp || vnode_vtype(vp) != VREG) {
        error = EINVAL;
        goto out;
    }
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    error = vnode_getattr(vp, &va, ctx);
    if (error) goto out;
    if (!VATTR_IS_SUPPORTED(&va, va_data_size) || !va.va_data_size ||
        va.va_data_size > ARK_BUFFER) {
        error = EINVAL;
        goto out;
    }
    error = vn_rdwr(UIO_READ, vp, buf, (int)va.va_data_size, 0, UIO_SYSSPACE,
        0, vfs_context_ucred(ctx), &resid, PROC_NULL);
    if (!error && resid) error = EIO;
    if (!error) {
        int result = enuma_data_ark_metadata_match((const uint8_t *)buf,
            (size_t)va.va_data_size);
        if (result < 0) error = EINVAL;
        else *match = result;
    }
out:
    vnode_put(vp);
    return error;
}

static int
ark_mkdir(vnode_t parent, const char *name, mount_t mp, vfs_context_t ctx,
    vnode_t *out)
{
    struct nameidata nd = {0};
    struct vnode_attr va;
    vnode_t dvp, vp;
    int created = 0, error = ark_dir(parent, name, mp, ctx, out);
    if (error != ENOENT) return error;
    NDINIT(&nd, CREATE, OP_MKDIR, LOCKPARENT | NOFOLLOW | USEDVP | NOCROSSMOUNT,
        UIO_SYSSPACE, CAST_USER_ADDR_T(name), ctx);
    nd.ni_cnd.cn_flags |= WILLBEDIR;
    nd.ni_dvp = parent;
    nd.ni_flag = NAMEI_COMPOUNDMKDIR;
again:
    error = namei(&nd);
    if (error) return error;
    dvp = nd.ni_dvp;
    vp = nd.ni_vp;
    if (dvp != parent || vnode_mount(dvp) != mp) {
        error = EXDEV;
    } else if (vp) {
        error = EEXIST;
    } else {
        VATTR_INIT(&va);
        VATTR_SET(&va, va_type, VDIR);
        VATTR_SET(&va, va_mode, 0755);
        VATTR_SET(&va, va_uid, 501);
        VATTR_SET(&va, va_gid, 501);
        error = vn_authorize_mkdir(dvp, &nd.ni_cnd, &va, ctx, NULL);
        if (!error) error = vn_create(dvp, &vp, &nd, &va, 0, 0, NULL, ctx);
        if (error == EKEEPLOOKING) {
            nd.ni_vp = vp;
            goto again;
        }
        if (!error) {
            int update = 0;
            created = 1;
            if (!vp->v_name) update |= VNODE_UPDATE_NAME;
            if (!vp->v_parent) update |= VNODE_UPDATE_PARENT;
            if (update) vnode_update_identity(vp, dvp, nd.ni_cnd.cn_nameptr,
                nd.ni_cnd.cn_namelen, nd.ni_cnd.cn_hash, update);
        }
    }
    nameidone(&nd);
    if (vp) vnode_put(vp);
    if (dvp) vnode_put(dvp);
    if (error && error != EEXIST) return error;
    error = ark_dir(parent, name, mp, ctx, out);
    if (!error && created) {
        error = ark_check_attrs(*out, 0755, ctx);
        if (error) {
            vnode_put(*out);
            *out = NULLVP;
        }
    }
    return error;
}

static int
ark_write(vnode_t parent, mount_t mp, vfs_context_t ctx)
{
    struct nameidata nd = {0};
    struct vnode_attr va;
    vnode_t old = NULLVP, vp;
    int error, close_error, resid = 0, mode = FWRITE | O_NOFOLLOW;
    error = vnode_lookupat("data_ark.plist", VNODE_LOOKUP_NOFOLLOW, &old, ctx, parent);
    if (error == ENOENT) {
        mode |= O_CREAT | O_EXCL;
    } else if (error) {
        return error;
    } else if (vnode_mount(old) != mp || vnode_vtype(old) != VREG) {
        vnode_put(old);
        return EINVAL;
    }
    NDINIT(&nd, LOOKUP, OP_OPEN, USEDVP | NOFOLLOW | NOCROSSMOUNT,
        UIO_SYSSPACE, CAST_USER_ADDR_T("data_ark.plist"), ctx);
    nd.ni_dvp = parent;
    VATTR_INIT(&va);
    if (!old) {
        VATTR_SET(&va, va_mode, 0600);
        VATTR_SET(&va, va_uid, 501);
        VATTR_SET(&va, va_gid, 501);
    }
    error = vn_open_auth(&nd, &mode, &va, NULLVP);
    if (error) goto out;
    vp = nd.ni_vp;
    if (vnode_mount(vp) != mp || vnode_vtype(vp) != VREG || (old && old != vp))
        error = EINVAL;
    if (!error && old) error = vnode_setsize(vp, 0, 0, ctx);
    if (!error) {
        error = vn_rdwr(UIO_WRITE, vp, (char *)ark_xml, sizeof(ark_xml) - 1, 0,
            UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, PROC_NULL);
        if (!error && resid) error = EIO;
    }
    if (!error) {
        VATTR_INIT(&va);
        VATTR_SET(&va, va_uid, 501);
        VATTR_SET(&va, va_gid, 501);
        error = vnode_setattr(vp, &va, ctx);
    }
    if (!error) {
        VATTR_INIT(&va);
        VATTR_SET(&va, va_mode, 0600);
        error = vnode_setattr(vp, &va, ctx);
    }
    if (!error) error = ark_check_attrs(vp, 0600, ctx);
    if (!error) error = VNOP_FSYNC(vp, MNT_WAIT, ctx);
    close_error = vn_close(vp, mode, ctx);
    vnode_put(vp);
    if (!error) error = close_error;
out:
    if (old) vnode_put(old);
    return error;
}

void
enuma_data_ark(dev_t expected)
{
    static const char *const path[] = {"containers", "Data", "System"};
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t root = NULLVP, parent = NULLVP, next = NULLVP, target = NULLVP;
    vnode_t library = NULLVP, internal = NULLVP, devvp = NULLVP;
    mount_t mp = NULL;
    char prefix[9] = "-";
    char *buf = NULL, *metadata = NULL;
    uio_t uio = NULL;
    unsigned scanned = 0, matches = 0;
    int error = 0, eof = 0, wrote = 0, match;

    if (native_ufs_store_mode() != 0) { error = EPERM; goto done; }
    error = vnode_lookup("/private/var", VNODE_LOOKUP_NOFOLLOW, &root, ctx);
    if (error) goto done;
    mp = vnode_mount(root);
    devvp = vfs_devvp(mp);
    if (!devvp || vnode_specrdev(devvp) != expected ||
        vnode_vtype(root) != VDIR || (vfs_flags(mp) & MNT_RDONLY) ||
        strcmp(vfs_statfs(mp)->f_fstypename, "apfs")) {
        error = EINVAL;
        goto done;
    }
    parent = root;
    root = NULLVP;
    for (unsigned i = 0; i < sizeof(path) / sizeof(path[0]); ++i) {
        error = ark_dir(parent, path[i], mp, ctx, &next);
        if (error) goto done;
        vnode_put(parent);
        parent = next;
        next = NULLVP;
    }
    buf = kalloc_data(ARK_BUFFER, Z_WAITOK);
    metadata = kalloc_data(ARK_BUFFER, Z_WAITOK);
    uio = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    if (!buf || !metadata || !uio) { error = ENOMEM; goto done; }
    while (!eof) {
        int entries = 0;
        off_t before = uio_offset(uio);
        uio_reset(uio, before, UIO_SYSSPACE, UIO_READ);
        error = uio_addiov(uio, CAST_USER_ADDR_T(buf), ARK_BUFFER);
        if (error) goto done;
        error = VNOP_READDIR(parent, uio, 0, &eof, &entries, ctx);
        if (error) goto done;
        size_t used = ARK_BUFFER - (size_t)uio_resid(uio);
        if (!used && !eof) { error = EIO; goto done; }
        for (size_t at = 0; at < used;) {
            size_t head = offsetof(struct dirent, d_name);
            if (used - at < head) { error = EINVAL; goto done; }
            struct dirent *entry = (struct dirent *)(buf + at);
            if (entry->d_reclen < head + 1 || entry->d_reclen > used - at ||
                entry->d_namlen >= entry->d_reclen - head ||
                entry->d_name[entry->d_namlen] != '\0') {
                error = EINVAL;
                goto done;
            }
            if (ark_uuid(entry->d_name, entry->d_namlen)) {
                if (++scanned > ARK_SCAN_LIMIT) { error = EOVERFLOW; goto done; }
                error = ark_dir(parent, entry->d_name, mp, ctx, &next);
                if (error) goto done;
                error = ark_metadata(next, mp, ctx, metadata, &match);
                if (error) goto done;
                if (match) {
                    if (++matches == 1) {
                        memcpy(prefix, entry->d_name, 8);
                        prefix[8] = 0;
                        target = next;
                        next = NULLVP;
                    } else {
                        error = EEXIST;
                        goto done;
                    }
                }
                if (next) { vnode_put(next); next = NULLVP; }
            }
            at += entry->d_reclen;
        }
        if (!eof && uio_offset(uio) == before) { error = EIO; goto done; }
    }
    if (!matches) { error = ENOENT; goto done; }
    error = ark_metadata(target, mp, ctx, metadata, &match);
    if (error || !match) { if (!error) error = EINVAL; goto done; }
    error = ark_mkdir(target, "Library", mp, ctx, &library);
    if (!error) error = ark_mkdir(library, "internal", mp, ctx, &internal);
    if (!error) { wrote = 1; error = ark_write(internal, mp, ctx); }
done:
    printf("ENUDATAARK: matched=%s write=%d result=%d\n",
        matches == 1 ? prefix : "none", wrote, error);
    if (uio) uio_free(uio);
    if (buf) kfree_data(buf, ARK_BUFFER);
    if (metadata) kfree_data(metadata, ARK_BUFFER);
    if (devvp) vnode_put(devvp);
    if (internal) vnode_put(internal);
    if (library) vnode_put(library);
    if (target) vnode_put(target);
    if (next) vnode_put(next);
    if (parent) vnode_put(parent);
    if (root) vnode_put(root);
}
