// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/dirent.h>
#include <sys/mount_internal.h>
#include <sys/uio_internal.h>
#include <sys/vnode_internal.h>
#include <uuid/uuid.h>
#include <kern/kalloc.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/crypto/sha2.h>
#include "EnumaDataArkMetadata.h"
#include "EnumaDataArkvPanel.h"

#define ARK_BUFFER 4096
#define ARK_SCAN_LIMIT 1024
#define ARK_POLL_MS 500
#define ARK_TIMEOUT_SEC 120

extern void thread_terminate_self(void);
static struct enuma_arkv_result report;
const struct enuma_arkv_result *enuma_arkv_sample;

static int
ark_dir(vnode_t parent, const char *name, mount_t mp, vfs_context_t ctx,
    vnode_t *out)
{
	*out = NULLVP;
	int error = vnode_lookupat(name, VNODE_LOOKUP_NOFOLLOW, out, ctx, parent);
	if (!error && (vnode_mount(*out) != mp || vnode_vtype(*out) != VDIR)) {
		vnode_put(*out);
		*out = NULLVP;
		return EINVAL;
	}
	return error;
}

static int
ark_metadata(vnode_t dir, mount_t mp, vfs_context_t ctx, char *buf, int *match,
    struct enuma_arkv_result *result)
{
	vnode_t vp = NULLVP;
	struct vnode_attr va;
	int resid = 0;
	*match = 0;
	int error = vnode_lookupat(".com.apple.mobile_container_manager.metadata.plist",
	    VNODE_LOOKUP_NOFOLLOW, &vp, ctx, dir);
	if (error) return error;
	if (vnode_mount(vp) != mp || vnode_vtype(vp) != VREG) {
		if (result && vnode_mount(vp) != mp) result->vol = "bad";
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
	if (error) goto out;
	*match = enuma_data_ark_metadata_match((const uint8_t *)buf, (size_t)va.va_data_size);
	if (*match < 0) {
		error = EINVAL;
	} else if (*match && result) {
		static const char hex[] = "0123456789abcdef";
		SHA256_CTX sha;
		uint8_t digest[32];
		SHA256_Init(&sha);
		SHA256_Update(&sha, buf, (size_t)va.va_data_size);
		SHA256_Final(digest, &sha);
		for (unsigned i = 0; i < sizeof(digest); ++i) {
			result->md[2 * i] = hex[digest[i] >> 4];
			result->md[2 * i + 1] = hex[digest[i] & 15];
		}
		struct vfs_attr fs;
		uuid_t expected;
		VFSATTR_INIT(&fs);
		VFSATTR_WANTED(&fs, f_uuid);
		if (!uuid_parse(XNU_OWNER_DATA_VOLUME_UUID, expected) &&
		    !vfs_getattr(mp, &fs, ctx) && VFSATTR_IS_SUPPORTED(&fs, f_uuid))
			result->vol = uuid_compare(fs.f_uuid, expected) ? "bad" : "ok";
	}
out:
	vnode_put(vp);
	return error;
}

static int
ark_scan(dev_t expected, struct enuma_arkv_result *result)
{
	static const char *const path[] = {"containers", "Data", "System"};
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t parent = NULLVP, next = NULLVP, target = NULLVP, devvp = NULLVP;
	char *buf = NULL, *metadata = NULL;
	uio_t uio = NULL;
	char uuid[37];
	unsigned scanned = 0;
	int eof = 0, match;
	int error = vnode_lookup("/private/var", VNODE_LOOKUP_NOFOLLOW, &parent, ctx);
	if (error) goto done;
	mount_t mp = vnode_mount(parent);
	devvp = vfs_devvp(mp);
	if (vnode_vtype(parent) != VDIR || strcmp(vfs_statfs(mp)->f_fstypename, "apfs") ||
	    (devvp && vnode_specrdev(devvp) != expected)) {
		result->vol = "bad";
		error = EXDEV;
		goto done;
	}
	if (!devvp) {
		error = ENODEV;
		goto done;
	}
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
			uuid_t parsed;
			if (entry->d_namlen == sizeof(uuid) - 1 && !uuid_parse(entry->d_name, parsed)) {
				if (++scanned > ARK_SCAN_LIMIT) { error = EOVERFLOW; goto done; }
				error = ark_dir(parent, entry->d_name, mp, ctx, &next);
				if (error) goto done;
				error = ark_metadata(next, mp, ctx, metadata, &match, NULL);
				if (error) goto done;
				if (match) {
					if (target) { error = EEXIST; goto done; }
					memcpy(uuid, entry->d_name, sizeof(uuid));
					target = next;
				} else {
					vnode_put(next);
				}
				next = NULLVP;
			}
			at += entry->d_reclen;
		}
		if (!eof && uio_offset(uio) == before) { error = EIO; goto done; }
	}
	if (!target) { error = ENOENT; goto done; }
	error = ark_metadata(target, mp, ctx, metadata, &match, result);
	if (!error && !match) error = ENOENT;
	if (!error) memcpy(result->uuid, uuid, sizeof(uuid));
done:
	if (uio) uio_free(uio);
	if (buf) kfree_data(buf, ARK_BUFFER);
	if (metadata) kfree_data(metadata, ARK_BUFFER);
	if (devvp) vnode_put(devvp);
	if (target) vnode_put(target);
	if (next) vnode_put(next);
	if (parent) vnode_put(parent);
	return error;
}

static void
ark_publish(const struct enuma_arkv_result *result, int error)
{
	report = *result;
	printf("ARKV uuid=%s md=%s vol=%s err=%d\n", result->uuid[0] ? result->uuid : "-",
	    result->md[0] ? result->md : "-", result->vol, error);
	// The existing init hook starts at most one worker, which publishes once.
	__atomic_store_n(&enuma_arkv_sample, &report, __ATOMIC_RELEASE);
}

static void
ark_worker(void *argument, wait_result_t wait_result)
{
	(void)wait_result;
	uint64_t end;
	clock_interval_to_deadline(ARK_TIMEOUT_SEC, NSEC_PER_SEC, &end);
	struct enuma_arkv_result result;
	int error;
	do {
		result = (struct enuma_arkv_result){.vol = "na"};
		error = ark_scan((dev_t)(uintptr_t)argument, &result);
		if (!error || error == EXDEV || mach_absolute_time() >= end) break;
		uint64_t next;
		clock_interval_to_deadline(ARK_POLL_MS, NSEC_PER_MSEC, &next);
		if (assert_wait_deadline((event_t)&report, THREAD_UNINT, MIN(next, end)) == THREAD_WAITING)
			thread_block(THREAD_CONTINUE_NULL);
	} while (mach_absolute_time() < end);
	ark_publish(&result, error);
	thread_terminate_self();
}

void
enuma_data_arkv(dev_t expected)
{
	thread_t thread;
	kern_return_t kr = kernel_thread_start(ark_worker, (void *)(uintptr_t)expected, &thread);
	if (kr == KERN_SUCCESS)
		thread_deallocate(thread);
	else
		ark_publish(&(struct enuma_arkv_result){.vol = "na"}, kr);
}
