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
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "EnumaDataArkMetadata.h"
#include "EnumaDataArkPanel.h"

#define ARK_BUFFER 4096
#define ARK_SCAN_LIMIT 1024
#define ARK_POLL_MS 500
#define ARK_TIMEOUT_SEC 120

extern unsigned native_ufs_store_mode(void);
extern void thread_terminate_self(void);
struct enuma_data_ark_report enuma_data_ark_report;
static uint32_t enuma_data_ark_claim;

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
ark_open(vnode_t parent, const char *name, mount_t mp, vfs_context_t ctx,
    int mode, vnode_t expected, vnode_t *out)
{
    struct nameidata nd = {0};
    struct vnode_attr va;
    *out = NULLVP;
    NDINIT(&nd, LOOKUP, OP_OPEN, USEDVP | NOFOLLOW | NOCROSSMOUNT,
        UIO_SYSSPACE, CAST_USER_ADDR_T(name), ctx);
    nd.ni_dvp = parent;
    VATTR_INIT(&va);
    if (mode & O_CREAT) {
        VATTR_SET(&va, va_mode, 0600);
        VATTR_SET(&va, va_uid, 501);
        VATTR_SET(&va, va_gid, 501);
    }
    int error = vn_open_auth(&nd, &mode, &va, NULLVP);
    if (error) return error;
    vnode_t vp = nd.ni_vp;
    if (vnode_mount(vp) != mp || vnode_vtype(vp) != VREG || (expected && vp != expected))
        error = EINVAL;
    if (!error && (mode & O_CREAT)) error = ark_check_attrs(vp, 0600, ctx);
    if (error) {
        (void)vn_close(vp, mode, ctx);
        vnode_put(vp);
        return error;
    }
    *out = vp;
    return 0;
}

static int
ark_size(vnode_t vp, vfs_context_t ctx, uint64_t *size)
{
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    int error = vnode_getattr(vp, &va, ctx);
    if (!error && !VATTR_IS_SUPPORTED(&va, va_data_size)) error = ENOTSUP;
    if (!error) *size = va.va_data_size;
    return error;
}

static int
ark_readback(vnode_t parent, mount_t mp, vfs_context_t ctx, char *buf)
{
    vnode_t vp = NULLVP;
    uint64_t size = 0;
    int resid = 0;
    int error = ark_open(parent, "data_ark.plist", mp, ctx, FREAD | O_NOFOLLOW, NULLVP, &vp);
    if (!error) error = ark_size(vp, ctx, &size);
    if (!error && (size > 8192 || size != sizeof(ark_xml) - 1)) error = EINVAL;
    if (!error) {
        error = vn_rdwr(UIO_READ, vp, buf, (int)size, 0, UIO_SYSSPACE,
            0, vfs_context_ucred(ctx), &resid, PROC_NULL);
        if (!error && resid) error = EIO;
        if (!error && memcmp(buf, ark_xml, (size_t)size)) error = EINVAL;
    }
    if (vp) {
        int close_error = vn_close(vp, FREAD | O_NOFOLLOW, ctx);
        vnode_put(vp);
        if (!error) error = close_error;
    }
    return error;
}

static int
ark_write(vnode_t target, mount_t mp, vfs_context_t ctx, char *buf,
    const char **present, int *skipped)
{
    vnode_t library = NULLVP, internal = NULLVP, old = NULLVP, vp = NULLVP;
    int mode = FWRITE | O_NOFOLLOW | O_CREAT | O_EXCL, resid = 0, read_error = 0;
    *skipped = 0;
    int error = ark_mkdir(target, "Library", mp, ctx, &library);
    if (!error) error = ark_mkdir(library, "internal", mp, ctx, &internal);
    if (error) goto out;
    error = vnode_lookupat("data_ark.plist", VNODE_LOOKUP_NOFOLLOW, &old, ctx, internal);
    if (error == ENOENT) {
        error = 0;
        *present = "no";
    } else if (!error) {
        *present = "yes";
        *skipped = 1;
        goto out;
    }
    if (error) goto out;
    error = ark_open(internal, "data_ark.plist", mp, ctx, mode, old, &vp);
    if (error == EEXIST) {
        *present = "yes";
        *skipped = 1;
        error = 0;
        goto out;
    }
    if (!error) {
        error = vn_rdwr(UIO_WRITE, vp, (char *)ark_xml, sizeof(ark_xml) - 1, 0,
            UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, PROC_NULL);
        if (!error && resid) error = EIO;
    }
    if (!error) error = VNOP_FSYNC(vp, MNT_WAIT, ctx);
    if (vp) {
        int close_error = vn_close(vp, mode, ctx);
        vnode_put(vp);
        if (!error) error = close_error;
    }
    read_error = ark_readback(internal, mp, ctx, buf);
    if (!error) error = read_error;
    printf("ARK read=%d\n", read_error);
out:
    if (old) vnode_put(old);
    if (internal) vnode_put(internal);
    if (library) vnode_put(library);
    return error;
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

static const char *
ark_plist_observe(vnode_t target, mount_t mp, vfs_context_t ctx)
{
    vnode_t library = NULLVP, internal = NULLVP, vp = NULLVP;
    struct vnode_attr va;
    const char *present = "na";
    uint64_t size = 0;
    int size_valid = 0;
    int error = ark_dir(target, "Library", mp, ctx, &library);
    if (!error) error = ark_dir(library, "internal", mp, ctx, &internal);
    if (!error)
        error = vnode_lookupat("data_ark.plist", VNODE_LOOKUP_NOFOLLOW, &vp, ctx, internal);
    if (error == ENOENT) {
        present = "no";
        error = 0;
    } else if (!error) {
        if (vnode_mount(vp) != mp || vnode_vtype(vp) != VREG) {
            error = EINVAL;
        } else {
            present = "yes";
            VATTR_INIT(&va);
            VATTR_WANTED(&va, va_data_size);
            error = vnode_getattr(vp, &va, ctx);
            if (!error && !VATTR_IS_SUPPORTED(&va, va_data_size)) error = ENOTSUP;
            if (!error) {
                size = va.va_data_size;
                size_valid = 1;
            }
        }
    }
    if (size_valid)
        printf("ENUDATAARK: target exists plist=%s size=%llu err=%d\n",
            present, (unsigned long long)size, error);
    else
        printf("ENUDATAARK: target exists plist=%s size=na err=%d\n", present, error);
    if (vp) vnode_put(vp);
    if (internal) vnode_put(internal);
    if (library) vnode_put(library);
    return present;
}

static int
enuma_data_ark_scan(dev_t expected, uint64_t end, struct enuma_data_ark_report *result)
{
    static const char *const path[] = {"containers", "Data", "System"};
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t root = NULLVP, parent = NULLVP, next = NULLVP, target = NULLVP;
    vnode_t devvp = NULLVP;
    mount_t mp = NULL;
    char prefix[9] = "-";
    char *buf = NULL, *metadata = NULL;
    uio_t uio = NULL;
    unsigned scanned = 0, parsed = 0, matches = 0;
    const char *state = "scan-error";
    const char *present = "na", *write = "pending";
    int error = 0, eof = 0, match, skipped = 0, stop = 0;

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
                if (error) { state = "metadata-bad"; goto done; }
                ++parsed;
                if (match) {
                    if (++matches == 1) {
                        memcpy(prefix, entry->d_name, 8);
                        prefix[8] = 0;
                        target = next;
                        next = NULLVP;
                    } else {
                        state = "multi";
                        goto done;
                    }
                }
                if (next) { vnode_put(next); next = NULLVP; }
            }
            at += entry->d_reclen;
        }
        if (!eof && uio_offset(uio) == before) { error = EIO; goto done; }
    }
    if (!matches) { state = scanned ? "no-match" : "empty"; goto done; }
    error = ark_metadata(target, mp, ctx, metadata, &match);
    if (error || !match) {
        if (!error) error = EINVAL;
        state = "metadata-bad";
        goto done;
    }
    state = "unique";
done:
    printf("ENUDATAARK: scan=%u parsed=%u target=%s state=%s err=%d\n",
        scanned, parsed, !strcmp(state, "unique") ? prefix : "none", state, error);
    if (!strcmp(state, "unique") && mach_absolute_time() >= end) {
        write = "na";
        stop = 1;
    } else if (!strcmp(state, "unique")) {
        present = ark_plist_observe(target, mp, ctx);
        if (mach_absolute_time() >= end) {
            write = "na";
        } else {
            error = ark_write(target, mp, ctx, buf, &present, &skipped);
            write = error ? "fail" : skipped ? "skip" : "ok";
            printf("ARK attempt=1 ok=%d write=%s err=%d\n", !error && !skipped, write, error);
        }
        stop = 1;
    }
    if (!strcmp(state, "multi")) { write = "na"; stop = 1; }
    result->scanned = scanned;
    result->parsed = parsed;
    result->state = state;
    result->plist = present;
    result->write = write;
    strlcpy(result->target,
        !strcmp(state, "unique") ? prefix : "none", sizeof(result->target));
    if (uio) uio_free(uio);
    if (buf) kfree_data(buf, ARK_BUFFER);
    if (metadata) kfree_data(metadata, ARK_BUFFER);
    if (devvp) vnode_put(devvp);
    if (target) vnode_put(target);
    if (next) vnode_put(next);
    if (parent) vnode_put(parent);
    if (root) vnode_put(root);
    return stop;
}

static void
enuma_data_ark_worker(void *argument, wait_result_t wait_result)
{
    (void)wait_result;
    dev_t expected = (dev_t)(uintptr_t)argument;
    uint64_t start = mach_absolute_time(), interval;
    clock_interval_to_absolutetime_interval(ARK_TIMEOUT_SEC, NSEC_PER_SEC, &interval);
    uint64_t end = start + interval;
    struct enuma_data_ark_report result = {
        .state = "scan-error", .plist = "na", .write = "pending", .target = "none"
    };
    for (;;) {
        int stop = 0;
        if (mach_absolute_time() < end)
            stop = enuma_data_ark_scan(expected, end, &result);
        uint64_t now = mach_absolute_time(), elapsed = 0;
        absolutetime_to_nanoseconds(now - start, &elapsed);
        result.waited = (unsigned)(elapsed / NSEC_PER_SEC);
        if (!stop && now >= end) { result.write = "na"; stop = 1; }
        enuma_data_ark_publish(&enuma_data_ark_report, &result);
        if (stop) break;
        uint64_t next;
        clock_interval_to_deadline(ARK_POLL_MS, NSEC_PER_MSEC, &next);
        if (next > end) next = end;
        if (assert_wait_deadline((event_t)&enuma_data_ark_claim, THREAD_UNINT, next) == THREAD_WAITING)
            thread_block(THREAD_CONTINUE_NULL);
    }
    thread_terminate_self();
}

void
enuma_data_ark(dev_t expected)
{
    uint32_t unclaimed = 0;
    if (!__atomic_compare_exchange_n(&enuma_data_ark_claim, &unclaimed, 1, 0,
        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    thread_t thread;
    kern_return_t kr = kernel_thread_start(enuma_data_ark_worker,
        (void *)(uintptr_t)expected, &thread);
    if (kr == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        struct enuma_data_ark_report result = {
            .state = "scan-error", .plist = "na", .write = "na", .target = "none"
        };
        enuma_data_ark_publish(&enuma_data_ark_report, &result);
        printf("ARK thread-start failed=%d\n", kr);
    }
}
