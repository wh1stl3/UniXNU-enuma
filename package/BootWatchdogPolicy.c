// SPDX-License-Identifier: MIT
// From HuajiFruit/UniXNU-sirius@ac0c900485f3c0cd18de9707579a1cdcd3365503,
// package/BootWatchdogPolicy.c. Watchdogd and lite>=1 paths are used.
// Called once, after scratch Data mounts and before PID 1 execs launchd.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <pexpert/pexpert.h>

static const char policy_head[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>";
static const char policy_watchdogd[] = "<key>com.apple.watchdogd</key><true/>";
static const char policy_tail[] = "</dict></plist>\n";
static const char lite_jobs[] =
    "com.apple.identityservicesd,com.apple.locationd,com.apple.CommCenter,com.apple.bluetoothd,"
    "com.apple.photoanalysisd,com.apple.mediaanalysisd,com.apple.mediastream.mstreamd,com.apple.icloud.searchpartyd,"
    "com.apple.findmy.findmybeaconingd,com.apple.familycircled,com.apple.financed,com.apple.softwareupdateservicesd,"
    "com.apple.ndoagent,com.apple.biomesyncd,com.apple.email.maild,com.apple.amsengagementd,com.apple.adid,com.apple.eyereliefd,"
    "com.apple.fairplayd.A2,com.apple.passd,com.apple.mobile.obliteration";
static const char lite2_jobs[] = "com.apple.iconservices.iconservicesagent";
static char policy[2048];

static int
append_job(const char **cursor)
{
    const char *label = *cursor;
    const char *end = label;
    while (*end && *end != ',') {
        ++end;
    }
    if (strlcat(policy, "<key>", sizeof(policy)) >= sizeof(policy)) {
        return EINVAL;
    }
    size_t at = strlen(policy), len = (size_t)(end - label);
    if (at + len >= sizeof(policy)) {
        return EINVAL;
    }
    memcpy(policy + at, label, len);
    policy[at + len] = '\0';
    *cursor = *end ? end + 1 : end;
    return strlcat(policy, "</key><true/>", sizeof(policy)) >= sizeof(policy) ? EINVAL : 0;
}

static void
enuma_ensure_ls_dirs(proc_t p, uint64_t scratch)
{
    static const struct {
        const char *path;
        uid_t uid;
        gid_t gid;
    } ls_dirs[] = {
        {"/private/var/containers", 0, 0},
        {"/private/var/containers/Bundle", 0, 0},
        {"/private/var/containers/Bundle/Application", 0, 0},
        {"/private/var/containers/Data", 0, 0},
        {"/private/var/containers/Data/Application", 0, 0},
        {"/private/var/containers/Data/PluginKitPlugin", 0, 0},
        {"/private/var/containers/Data/InternalDaemon", 0, 0},
        {"/private/var/containers/Data/Temp", 0, 0},
        {"/private/var/containers/Shared", 0, 0},
        {"/private/var/containers/Shared/SystemGroup", 0, 0},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache", 0, 0},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library", 0, 0},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches", 0, 0},
        {"/private/var/mobile/Containers", 501, 501},
        {"/private/var/mobile/Containers/Data", 501, 501},
        {"/private/var/mobile/Containers/Data/Application", 501, 501},
        {"/private/var/mobile/Containers/Data/PluginKitPlugin", 501, 501},
        {"/private/var/mobile/Containers/Data/InternalDaemon", 501, 501},
        {"/private/var/mobile/Containers/Shared", 501, 501},
        {"/private/var/mobile/Containers/Shared/AppGroup", 501, 501},
        {"/private/var/mobile/Library/Caches", 501, 501},
        {"/private/var/mobile/Library/Caches/com.apple.LaunchServices", 501, 501},
        {"/private/var/mobile/Library/Caches/com.apple.IconsCache", 501, 501},
    };
    unsigned created = 0, existed = 0, failed = 0;

    for (size_t i = 0; i < sizeof(ls_dirs) / sizeof(ls_dirs[0]); ++i) {
        const char *dir = ls_dirs[i].path;
        size_t len = strlen(dir) + 1;
        int32_t result = 0;
        int error = copyout(dir, scratch, len);
        if (error) {
            printf("enuma ls dirs: copyout %s errno=%d\n", dir, error);
            ++failed;
            continue;
        }
        struct mkdir_args md = {.path = scratch, .mode = 0755};
        error = mkdir(p, &md, &result);
        if (error == EEXIST) {
            ++existed;
            continue;
        }
        if (error) {
            printf("enuma ls dirs: mkdir %s errno=%d\n", dir, error);
            ++failed;
            continue;
        }
        struct open_args op = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
        error = open(p, &op, &result);
        if (error) {
            printf("enuma ls dirs: open %s errno=%d\n", dir, error);
            ++failed;
            continue;
        }
        int fd = result;
        struct fchown_args owner = {.fd = fd, .uid = ls_dirs[i].uid, .gid = ls_dirs[i].gid};
        struct fchmod_args mode = {.fd = fd, .mode = 0755};
        int chown_err = fchown(p, &owner, &result);
        int chmod_err = fchmod(p, &mode, &result);
        struct close_args cl = {.fd = fd};
        int close_err = sys_close(p, &cl, &result);
        if (chown_err || chmod_err || close_err) {
            printf("enuma ls dirs: %s chown=%d chmod=%d close=%d\n",
                   dir, chown_err, chmod_err, close_err);
            ++failed;
            continue;
        }
        ++created;
    }
    printf("enuma ls dirs: created=%u existed=%u failed=%u\n", created, existed, failed);
}

int sheng_boot_watchdog_policy(void *, uint64_t);

int
sheng_boot_watchdog_policy(void *process, uint64_t scratch)
{
    proc_t p = process;
    int watchdog = 0, lite = 0, error, fd = -1;
    int32_t result = 0;
    enuma_ensure_ls_dirs(p, scratch);
    PE_parse_boot_argn("sheng-disable-watchdogd", &watchdog, sizeof(watchdog));
    PE_parse_boot_argn("sheng-lite", &lite, sizeof(lite));
    if (watchdog != 1 && lite < 1) {
        return 0;
    }

    strlcpy(policy, policy_head, sizeof(policy));
    if (watchdog == 1) {
        strlcat(policy, policy_watchdogd, sizeof(policy));
    }
    if (lite >= 1) {
        for (const char *job = lite_jobs; *job;) {
            if ((error = append_job(&job))) {
                return error;
            }
        }
    }
    if (lite >= 2) {
        for (const char *job = lite2_jobs; *job;) {
            if ((error = append_job(&job))) {
                return error;
            }
        }
    }
    if (strlcat(policy, policy_tail, sizeof(policy)) >= sizeof(policy)) {
        return EINVAL;
    }
    static const char directory[] = "/private/var/db/com.apple.xpc.launchd";
    static const char path[] = "/private/var/db/com.apple.xpc.launchd/disabled.plist";
    if ((error = copyout(directory, scratch, sizeof(directory)))) {
        goto done;
    }
    struct mkdir_args md = {.path = scratch, .mode = 0755};
    error = mkdir(p, &md, &result);
    if (error && error != EEXIST) {
        goto done;
    }
    if ((error = copyout(path, scratch, sizeof(path)))) {
        goto done;
    }
    struct open_args op = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, .mode = 0644};
    if ((error = open(p, &op, &result))) {
        goto done;
    }
    fd = result;
    // Keep the pre-existing SystemOS exec environment at +0x400 and above intact.
    for (size_t sent = 0, total = strlen(policy); sent < total;) {
        size_t piece = MIN(total - sent, (size_t)0x1f0);
        if ((error = copyout(policy + sent, scratch + 0x200, piece))) {
            goto done;
        }
        struct write_args wr = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = piece};
        user_ssize_t written = 0;
        if ((error = write(p, &wr, &written))) {
            goto done;
        }
        if (written != (user_ssize_t)piece) {
            error = EIO;
            goto done;
        }
        sent += piece;
    }
    struct fchown_args owner = {.fd = fd, .uid = 0, .gid = 0};
    struct fchmod_args mode = {.fd = fd, .mode = 0644};
    struct fsync_args sync = {.fd = fd};
    struct fstat64_args sa = {.fd = fd, .ub = scratch + 0x800};
    struct stat64 st = {0};
    if ((error = fchown(p, &owner, &result)) ||
        (error = fchmod(p, &mode, &result)) ||
        (error = fsync(p, &sync, &result)) ||
        (error = sys_fstat64(p, &sa, &result)) ||
        (error = copyin(sa.ub, &st, sizeof(st)))) {
        goto done;
    }
    if (st.st_uid != 0 || st.st_gid != 0 || !S_ISREG(st.st_mode) ||
        (st.st_mode & 0777) != 0644 || st.st_size != (off_t)strlen(policy)) {
        error = EINVAL;
    }
done:
    if (fd >= 0) {
        struct close_args cl = {.fd = fd};
        int close_error = sys_close(p, &cl, &result);
        if (!error) {
            error = close_error;
        }
    }
    if (!error) {
        static const char marker[] = "/private/var/db/com.apple.xpc.launchd/disabled.migrated";
        error = copyout(marker, scratch, sizeof(marker));
        if (!error) {
            struct open_args mark = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, .mode = 0644};
            error = open(p, &mark, &result);
            if (!error) {
                struct close_args cl = {.fd = result};
                error = sys_close(p, &cl, &result);
            } else if (error == EEXIST) {
                error = 0;
            }
        }
    }
    printf("enuma launch policy: watchdogd=%d lite=%d errno=%d\n", watchdog == 1, lite, error);
    return error;
}
