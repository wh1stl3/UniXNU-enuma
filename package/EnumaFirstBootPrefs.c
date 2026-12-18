// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dedicated pre-launchd persistent Data volume preparation for enuma:
//   1. Ensures LaunchServices / MobileContainerManager directory hierarchy exists with proper owners.
//   2. Ensures skip-setup XML preference plists exist (replacing MC_CLOUD_UI_TEXT_FIXUP without
//      requiring data.dbr re-seeding or volume reset).
// Called once after persistent UFS Data volume mounts and before PID 1 execs launchd.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <sys/dirent.h>

static void
enuma_ensure_ls_dirs(proc_t p, uint64_t scratch)
{
    static const struct {
        const char *path;
        uid_t uid;
        gid_t gid;
        mode_t mode;
    } ls_dirs[] = {
        {"/private/var/containers", 0, 0, 0755},
        {"/private/var/containers/Bundle", 0, 0, 0755},
        {"/private/var/containers/Bundle/Application", 0, 0, 0755},
        {"/private/var/containers/Data", 0, 0, 0755},
        {"/private/var/containers/Data/Application", 0, 0, 0755},
        {"/private/var/containers/Data/PluginKitPlugin", 0, 0, 0755},
        {"/private/var/containers/Data/InternalDaemon", 0, 0, 0755},
        {"/private/var/containers/Data/Temp", 0, 0, 0755},
        {"/private/var/containers/Shared", 0, 0, 0755},
        {"/private/var/containers/Shared/SystemGroup", 0, 0, 0755},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache", 501, 501, 0777},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library", 501, 501, 0777},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches", 501, 501, 0777},
        {"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache", 501, 501, 0777},
        {"/private/var/mobile/Containers", 501, 501, 0755},
        {"/private/var/mobile/Containers/Data", 501, 501, 0755},
        {"/private/var/mobile/Containers/Data/Application", 501, 501, 0755},
        {"/private/var/mobile/Containers/Data/PluginKitPlugin", 501, 501, 0755},
        {"/private/var/mobile/Containers/Data/InternalDaemon", 501, 501, 0755},
        {"/private/var/mobile/Containers/Shared", 501, 501, 0755},
        {"/private/var/mobile/Containers/Shared/AppGroup", 501, 501, 0755},
        {"/private/var/mobile/Library/Caches", 501, 501, 0755},
        {"/private/var/mobile/Library/Caches/com.apple.LaunchServices", 501, 501, 0755},
        {"/private/var/mobile/Library/Caches/com.apple.IconsCache", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/org.unixnu.metal", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/mesa_shader_cache", 501, 501, 0777},
    };
    unsigned created = 0, existed = 0, failed = 0;

    for (size_t i = 0; i < sizeof(ls_dirs) / sizeof(ls_dirs[0]); ++i) {
        const char *dir = ls_dirs[i].path;
        mode_t want_mode = ls_dirs[i].mode;
        size_t len = strlen(dir) + 1;
        int32_t result = 0;
        int error = copyout(dir, scratch, len);
        if (error) {
            ++failed;
            continue;
        }
        struct mkdir_args md = {.path = scratch, .mode = want_mode};
        error = mkdir(p, &md, &result);
        if (error == EEXIST) {
            if (want_mode == 0777) {
                struct open_args op = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
                if (open(p, &op, &result) == 0) {
                    int fd = result;
                    struct fchmod_args mode = {.fd = fd, .mode = want_mode};
                    (void)fchmod(p, &mode, &result);
                    struct close_args cl = {.fd = fd};
                    (void)sys_close(p, &cl, &result);
                }
            }
            ++existed;
            continue;
        }
        if (error) {
            ++failed;
            continue;
        }
        struct open_args op = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
        error = open(p, &op, &result);
        if (error) {
            ++failed;
            continue;
        }
        int fd = result;
        struct fchown_args owner = {.fd = fd, .uid = ls_dirs[i].uid, .gid = ls_dirs[i].gid};
        struct fchmod_args mode = {.fd = fd, .mode = want_mode};
        int chown_err = fchown(p, &owner, &result);
        int chmod_err = fchmod(p, &mode, &result);
        struct close_args cl = {.fd = fd};
        int close_err = sys_close(p, &cl, &result);
        if (chown_err || chmod_err || close_err) {
            ++failed;
            continue;
        }
        ++created;
    }
    printf("enuma ls dirs: created=%u existed=%u failed=%u\n", created, existed, failed);
}

static int
enuma_arm_staged_app_migration(proc_t p, uint64_t scratch)
{
    static const char staged_dir[] = "/private/var/staged_system_apps";
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-staged-mig-v2";
    static const char mig_src[] = "/private/var/mobile/Library/Preferences/com.apple.migration.plist";
    static const char mig_dst[] = "/private/var/mobile/Library/Preferences/com.apple.migration.plist.pre-staged";

    if (copyout(staged_dir, scratch, sizeof(staged_dir)) != 0)
        return 0;
    struct open_args staged_oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
    int32_t dfd = -1;
    if (open(p, &staged_oa, &dfd) != 0 || dfd < 0)
        return 0;
    struct close_args staged_cl = {.fd = dfd};
    int32_t res = 0;
    (void)sys_close(p, &staged_cl, &res);

    /* Ensure SpringBoard dir exists so the one-shot marker can be created on both fresh and existing Data volumes. */
    if (copyout(sb_dir, scratch, sizeof(sb_dir)) != 0)
        return 0;
    struct mkdir_args sb_md = {.path = scratch, .mode = 0755};
    int mk_err = mkdir(p, &sb_md, &res);
    if (mk_err == 0) {
        struct open_args sb_oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
        int32_t sfd = -1;
        if (open(p, &sb_oa, &sfd) == 0 && sfd >= 0) {
            struct fchown_args ow = {.fd = sfd, .uid = 501, .gid = 501};
            struct fchmod_args ch = {.fd = sfd, .mode = 0755};
            (void)fchown(p, &ow, &res);
            (void)fchmod(p, &ch, &res);
            struct close_args cl = {.fd = sfd};
            (void)sys_close(p, &cl, &res);
        }
    } else if (mk_err != EEXIST) {
        return 0;
    }

    /* Atomically create one-shot marker; EEXIST means migration was already triggered on a prior boot. */
    if (copyout(marker, scratch, sizeof(marker)) != 0)
        return 0;
    struct open_args moa = {
        .path = scratch,
        .flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
        .mode = 0644,
    };
    int32_t mfd = -1;
    if (open(p, &moa, &mfd) != 0 || mfd < 0)
        return 0;
    struct fchown_args mow = {.fd = mfd, .uid = 501, .gid = 501};
    struct fsync_args msy = {.fd = mfd};
    struct close_args mcl = {.fd = mfd};
    (void)fchown(p, &mow, &res);
    (void)fsync(p, &msy, &res);
    (void)sys_close(p, &mcl, &res);

    unsigned renamed = 0;
    if (copyout(mig_src, scratch, sizeof(mig_src)) == 0 &&
        copyout(mig_dst, scratch + 0x200, sizeof(mig_dst)) == 0) {
        struct rename_args ra = {.from = scratch, .to = scratch + 0x200};
        int32_t rres = 0;
        if (rename(p, &ra, &rres) == 0)
            renamed = 1;
    }
    printf("enuma staged-mig: armed one-shot SystemAppMigrator (renamed=%u)\n", renamed);
    return 1;
}

static void
enuma_ensure_skip_setup_plists(proc_t p, uint64_t scratch)
{
    static const char *const dirs[] = {
        "/private/var/mobile",
        "/private/var/mobile/Library",
        "/private/var/mobile/Library/Preferences",
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        int32_t res = 0;
        if (copyout(dirs[i], scratch, strlen(dirs[i]) + 1))
            continue;
        struct mkdir_args md = {.path = scratch, .mode = 0755};
        if (mkdir(p, &md, &res) == 0) {
            struct open_args op = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
            if (open(p, &op, &res) == 0) {
                int fd = res;
                struct fchown_args ow = {.fd = fd, .uid = 501, .gid = 501};
                struct fchmod_args ch = {.fd = fd, .mode = 0755};
                (void)fchown(p, &ow, &res);
                (void)fchmod(p, &ch, &res);
                struct close_args cl = {.fd = fd};
                (void)sys_close(p, &cl, &res);
            }
        }
    }

    /* Do NOT delete com.apple.migration.plist: SystemAppMigrator never posts UI completion on 21H461 (hangs at logo). */
    (void)enuma_arm_staged_app_migration;
    const int skip_migration_plist = 0;

    static const struct {
        const char *path;
        const char *body;
        int overwrite;
        int skip_for_staged_mig;
    } plists[] = {
        {
            "/private/var/mobile/Library/Preferences/com.apple.managedconfiguration.notbackedup.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>LockdownActivationIndicatesCloudConfigurationAvailable</key><false/>"
            "</dict></plist>\n",
            1,
            0,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.springboard.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>MCForceShowCloudConfigurationUI</key><false/>"
            "<key>BKNoWatchdogs</key><true/>"
            "</dict></plist>\n",
            0,
            0,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>SetupDone</key><true/>"
            "<key>SetupFinishedAllSteps</key><true/>"
            "<key>SetupVersion</key><integer>11</integer>"
            "<key>daemonizeNeedsToRun</key><false/>"
            "</dict></plist>\n",
            0,
            0,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>ShouldRunDiagnosticsMiniBuddy</key><false/>"
            "<key>ShouldRunHSA2MiniBuddy</key><false/>"
            "<key>ShouldRunKeychainSyncMiniBuddy</key><false/>"
            "<key>ShouldRunMesaMiniBuddy</key><false/>"
            "<key>ShouldRunPaymentMiniBuddy</key><false/>"
            "<key>ShouldRunStandardMiniBuddy</key><false/>"
            "<key>SilentICDPUpgrade</key><false/>"
            "</dict></plist>\n",
            0,
            0,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.migration.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>LastSystemVersion</key><string>21H461</string>"
            "<key>DMUserDataDisposition</key><dict>"
            "<key>SyntheticDidUpgrade</key><false/>"
            "<key>buildVersion</key><string>21H461</string>"
            "</dict></dict></plist>\n",
            1,
            0,
        },
    };

    unsigned written_n = 0, existed_n = 0, failed_n = 0;
    for (size_t i = 0; i < sizeof(plists) / sizeof(plists[0]); ++i) {
        if (skip_migration_plist && plists[i].skip_for_staged_mig)
            continue;
        int32_t res = 0;
        if (copyout(plists[i].path, scratch, strlen(plists[i].path) + 1)) {
            ++failed_n;
            continue;
        }
        int flags = O_WRONLY | O_CREAT | O_NOFOLLOW | (plists[i].overwrite ? O_TRUNC : O_EXCL);
        struct open_args op = {.path = scratch, .flags = flags, .mode = 0600};
        int err = open(p, &op, &res);
        if (err == EEXIST) {
            ++existed_n;
            continue;
        }
        if (err) {
            ++failed_n;
            continue;
        }
        int fd = res;
        size_t total = strlen(plists[i].body);
        int werr = 0;
        for (size_t sent = 0; sent < total;) {
            size_t piece = MIN(total - sent, (size_t)0x1f0);
            if ((werr = copyout(plists[i].body + sent, scratch + 0x200, piece)))
                break;
            struct write_args wr = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = piece};
            user_ssize_t nwr = 0;
            if ((werr = write(p, &wr, &nwr)) || nwr != (user_ssize_t)piece) {
                if (!werr) werr = EIO;
                break;
            }
            sent += piece;
        }
        struct fchown_args ow = {.fd = fd, .uid = 501, .gid = 501};
        struct fchmod_args ch = {.fd = fd, .mode = 0600};
        struct fsync_args sy = {.fd = fd};
        struct close_args cl = {.fd = fd};
        if (!werr) {
            (void)fchown(p, &ow, &res);
            (void)fchmod(p, &ch, &res);
            (void)fsync(p, &sy, &res);
            ++written_n;
        } else {
            ++failed_n;
        }
        (void)sys_close(p, &cl, &res);
    }
    printf("enuma skip-setup plists: written=%u existed=%u failed=%u\n", written_n, existed_n, failed_n);
}

static void
enuma_clear_stale_icons_cache(proc_t p, uint64_t scratch)
{
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-icons-cleared";
    static const struct {
        const char *src;
        const char *dst;
    } moves[] = {
        {
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache",
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache.stale",
        },
        {
            "/private/var/mobile/Library/Caches/com.apple.IconsCache",
            "/private/var/mobile/Library/Caches/com.apple.IconsCache.stale",
        },
    };
    unsigned cleared = 0, skipped = 0, failed = 0;

    if (copyout(sb_dir, scratch, sizeof(sb_dir)) != 0) {
        ++failed;
        printf("enuma icons cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct open_args dir_oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY, .mode = 0};
    int32_t dfd = -1;
    if (open(p, &dir_oa, &dfd) != 0 || dfd < 0) {
        ++skipped;
        printf("enuma icons cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct close_args dcl = {.fd = dfd};
    int32_t dres = 0;
    (void)sys_close(p, &dcl, &dres);

    if (copyout(marker, scratch, sizeof(marker)) != 0) {
        ++failed;
        printf("enuma icons cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct open_args check_oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &check_oa, &fd) == 0 && fd >= 0) {
        struct close_args cla = {.fd = fd};
        int32_t cres = 0;
        (void)sys_close(p, &cla, &cres);
        ++skipped;
        printf("enuma icons cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }

    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); ++i) {
        if (copyout(moves[i].src, scratch, strlen(moves[i].src) + 1) == 0 &&
            copyout(moves[i].dst, scratch + 0x200, strlen(moves[i].dst) + 1) == 0) {
            struct rename_args ra = {.from = scratch, .to = scratch + 0x200};
            int32_t rres = 0;
            if (rename(p, &ra, &rres) == 0) {
                ++cleared;
            }
        }
    }

    if (copyout(marker, scratch, sizeof(marker)) == 0) {
        struct open_args moa = {
            .path = scratch,
            .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
            .mode = 0644,
        };
        fd = -1;
        if (open(p, &moa, &fd) == 0 && fd >= 0) {
            struct fchown_args ca = {.fd = fd, .uid = 501, .gid = 501};
            int32_t cres = 0;
            (void)fchown(p, &ca, &cres);
            struct close_args cla = {.fd = fd};
            (void)sys_close(p, &cla, &cres);
        } else {
            ++failed;
        }
    } else {
        ++failed;
    }
    printf("enuma icons cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
}

static void
enuma_clear_stale_mg_cache(proc_t p, uint64_t scratch)
{
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-mg-2732-restore";
    static const char src[] =
        "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist";
    static const char dst[] =
        "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist.stale";
    unsigned cleared = 0, skipped = 0, failed = 0;

    if (copyout(sb_dir, scratch, sizeof(sb_dir)) != 0) {
        ++failed;
        return;
    }
    struct open_args dir_oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY, .mode = 0};
    int32_t dfd = -1;
    if (open(p, &dir_oa, &dfd) != 0 || dfd < 0) {
        ++skipped;
        return;
    }
    struct close_args dcl = {.fd = dfd};
    int32_t dres = 0;
    (void)sys_close(p, &dcl, &dres);

    if (copyout(marker, scratch, sizeof(marker)) != 0) {
        ++failed;
        return;
    }
    struct open_args check_oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &check_oa, &fd) == 0 && fd >= 0) {
        struct close_args cla = {.fd = fd};
        int32_t cres = 0;
        (void)sys_close(p, &cla, &cres);
        ++skipped;
        return;
    }

    if (copyout(src, scratch, sizeof(src)) == 0 &&
        copyout(dst, scratch + 0x200, sizeof(dst)) == 0) {
        struct rename_args ra = {.from = scratch, .to = scratch + 0x200};
        int32_t rres = 0;
        if (rename(p, &ra, &rres) == 0) {
            ++cleared;
        }
    }

    if (copyout(marker, scratch, sizeof(marker)) == 0) {
        struct open_args moa = {
            .path = scratch,
            .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
            .mode = 0644,
        };
        fd = -1;
        if (open(p, &moa, &fd) == 0 && fd >= 0) {
            struct fchown_args ca = {.fd = fd, .uid = 501, .gid = 501};
            int32_t cres = 0;
            (void)fchown(p, &ca, &cres);
            struct close_args cla = {.fd = fd};
            (void)sys_close(p, &cla, &cres);
        } else {
            ++failed;
        }
    }
    printf("enuma mobilegestalt cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
}

int64_t enuma_rtc_preloaded_offset = 0;
uint32_t enuma_rtc_preloaded_valid = 0;

static void
enuma_restore_rtc_offset(proc_t p, uint64_t scratch)
{
    static const char path[] = "/private/var/db/unixnu-rtc-offset";
    if (copyout(path, scratch, sizeof(path)) != 0) return;
    struct open_args oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &oa, &fd) != 0 || fd < 0) {
        // Pre-create empty file so EnumaRtc.cpp persist_offset_to_vfs() can vnode_lookup + vn_rdwr safely.
        struct open_args coa = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_NOFOLLOW, .mode = 0644};
        int32_t cfd = -1;
        if (open(p, &coa, &cfd) == 0 && cfd >= 0) {
            struct close_args ccl = {.fd = cfd};
            int32_t ccres = 0;
            (void)sys_close(p, &ccl, &ccres);
        }
        return;
    }
    struct read_args ra = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = 63};
    user_ssize_t nrd = 0;
    int rerr = read(p, &ra, &nrd);
    struct close_args cl = {.fd = fd};
    int32_t cres = 0;
    (void)sys_close(p, &cl, &cres);
    if (rerr != 0 || nrd <= 0 || nrd > 63) return;
    char buf[64];
    memset(buf, 0, sizeof(buf));
    if (copyin(scratch + 0x200, buf, (size_t)nrd) != 0) return;
    int neg = 0;
    size_t i = 0;
    if (buf[i] == '-') { neg = 1; ++i; }
    else if (buf[i] == '+') { ++i; }
    if (i >= (size_t)nrd || buf[i] < '0' || buf[i] > '9') return;
    int64_t val = 0;
    while (i < (size_t)nrd && buf[i] >= '0' && buf[i] <= '9') {
        val = val * 10 + (int64_t)(buf[i] - '0');
        ++i;
    }
    if (neg) val = -val;
    enuma_rtc_preloaded_offset = val;
    enuma_rtc_preloaded_valid = 1u;
    printf("enuma rtc: restored offset=%lld\n", (long long)val);
}

static unsigned
enuma_unlink_ls_csstores_in_parent(proc_t p, uint64_t scratch, const char *parent)
{
    unsigned removed = 0;
    if (copyout(parent, scratch, strlen(parent) + 1) != 0)
        return 0;
    struct open_args oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
    int32_t dfd = -1;
    if (open(p, &oa, &dfd) != 0 || dfd < 0)
        return 0;

    static char dirbuf[4096];
    static char subbuf[4096];
    char caches_path[256];
    char file_path[320];
    int64_t pos = 0;
    for (;;) {
        if (copyout(&pos, scratch + 0x400, sizeof(pos)) != 0)
            break;
        struct getdirentries64_args ga = {
            .fd = dfd,
            .buf = scratch + 0x800,
            .bufsize = 2048,
            .position = scratch + 0x400,
        };
        user_ssize_t nread = 0;
        if (getdirentries64(p, &ga, &nread) != 0 || nread <= 0)
            break;
        if ((size_t)nread > sizeof(dirbuf))
            nread = (user_ssize_t)sizeof(dirbuf);
        if (copyin(scratch + 0x800, dirbuf, (size_t)nread) != 0)
            break;
        (void)copyin(scratch + 0x400, &pos, sizeof(pos));

        size_t off = 0;
        while (off + offsetof(struct direntry, d_name) < (size_t)nread) {
            struct direntry *de = (struct direntry *)(dirbuf + off);
            if (de->d_reclen == 0 || off + de->d_reclen > (size_t)nread)
                break;
            if (de->d_namlen > 0 && de->d_name[0] != '.') {
                snprintf(caches_path, sizeof(caches_path), "%s/%.*s/Library/Caches",
                         parent, (int)de->d_namlen, de->d_name);
                if (copyout(caches_path, scratch, strlen(caches_path) + 1) == 0) {
                    struct open_args coa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
                    int32_t cfd = -1;
                    if (open(p, &coa, &cfd) == 0 && cfd >= 0) {
                        int64_t cpos = 0;
                        for (;;) {
                            if (copyout(&cpos, scratch + 0x410, sizeof(cpos)) != 0)
                                break;
                            struct getdirentries64_args cga = {
                                .fd = cfd,
                                .buf = scratch + 0x1000,
                                .bufsize = 2048,
                                .position = scratch + 0x410,
                            };
                            user_ssize_t cnread = 0;
                            if (getdirentries64(p, &cga, &cnread) != 0 || cnread <= 0)
                                break;
                            if ((size_t)cnread > sizeof(subbuf))
                                cnread = (user_ssize_t)sizeof(subbuf);
                            if (copyin(scratch + 0x1000, subbuf, (size_t)cnread) != 0)
                                break;
                            (void)copyin(scratch + 0x410, &cpos, sizeof(cpos));
                            size_t coff = 0;
                            while (coff + offsetof(struct direntry, d_name) < (size_t)cnread) {
                                struct direntry *cde = (struct direntry *)(subbuf + coff);
                                if (cde->d_reclen == 0 || coff + cde->d_reclen > (size_t)cnread)
                                    break;
                                if (cde->d_namlen >= 25 &&
                                    strncmp(cde->d_name, "com.apple.LaunchServices-", 25) == 0) {
                                    snprintf(file_path, sizeof(file_path), "%s/%.*s",
                                             caches_path, (int)cde->d_namlen, cde->d_name);
                                    if (copyout(file_path, scratch + 0x200, strlen(file_path) + 1) == 0) {
                                        struct unlink_args ua = {.path = scratch + 0x200};
                                        int32_t ures = 0;
                                        if (unlink(p, &ua, &ures) == 0) {
                                            ++removed;
                                        }
                                    }
                                }
                                coff += cde->d_reclen;
                            }
                        }
                        struct close_args ccl = {.fd = cfd};
                        int32_t ccres = 0;
                        (void)sys_close(p, &ccl, &ccres);
                    }
                }
            }
            off += de->d_reclen;
        }
    }
    struct close_args dcl = {.fd = dfd};
    int32_t dres = 0;
    (void)sys_close(p, &dcl, &dres);
    return removed;
}

static void
enuma_clear_stale_widgets_and_poster_cache(proc_t p, uint64_t scratch)
{
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-widgets-v2";
    static const struct {
        const char *src;
        const char *dst;
    } moves[] = {
        {
            "/private/var/db/lsd/com.apple.LaunchServices-05028-v2.csstore",
            "/private/var/db/lsd/com.apple.LaunchServices-05028-v2.csstore.stale-w2",
        },
        {
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache",
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache.stale-w2",
        },
        {
            "/private/var/mobile/Library/Caches/com.apple.IconsCache",
            "/private/var/mobile/Library/Caches/com.apple.IconsCache.stale-w2",
        },
        {
            "/private/var/mobile/Library/Caches/com.apple.chronod",
            "/private/var/mobile/Library/Caches/com.apple.chronod.stale-w2",
        },
        {
            "/private/var/mobile/Library/PosterBoard",
            "/private/var/mobile/Library/PosterBoard.stale-w2",
        },
        {
            "/private/var/mobile/Library/SplashBoard/Snapshots",
            "/private/var/mobile/Library/SplashBoard/Snapshots.stale-w2",
        },
    };
    unsigned cleared = 0, skipped = 0, failed = 0;

    if (copyout(sb_dir, scratch, sizeof(sb_dir)) != 0) {
        ++failed;
        printf("enuma widgets/poster cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct open_args dir_oa = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY, .mode = 0};
    int32_t dfd = -1;
    if (open(p, &dir_oa, &dfd) != 0 || dfd < 0) {
        ++skipped;
        printf("enuma widgets/poster cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct close_args dcl = {.fd = dfd};
    int32_t dres = 0;
    (void)sys_close(p, &dcl, &dres);

    if (copyout(marker, scratch, sizeof(marker)) != 0) {
        ++failed;
        printf("enuma widgets/poster cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }
    struct open_args check_oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &check_oa, &fd) == 0 && fd >= 0) {
        struct close_args cla = {.fd = fd};
        int32_t cres = 0;
        (void)sys_close(p, &cla, &cres);
        ++skipped;
        printf("enuma widgets/poster cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
        return;
    }

    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); ++i) {
        if (copyout(moves[i].src, scratch, strlen(moves[i].src) + 1) == 0 &&
            copyout(moves[i].dst, scratch + 0x200, strlen(moves[i].dst) + 1) == 0) {
            struct rename_args ra = {.from = scratch, .to = scratch + 0x200};
            int32_t rres = 0;
            if (rename(p, &ra, &rres) == 0) {
                ++cleared;
            }
        }
    }
    // Peer fix (j716f): also unlink lsd container com.apple.LaunchServices-* so bindfs_vget rebuilds widget extensions.
    cleared += enuma_unlink_ls_csstores_in_parent(p, scratch, "/private/var/mobile/Containers/Data/InternalDaemon");
    cleared += enuma_unlink_ls_csstores_in_parent(p, scratch, "/private/var/containers/Data/InternalDaemon");
    cleared += enuma_unlink_ls_csstores_in_parent(p, scratch, "/private/var/containers/Data/System");

    if (copyout(marker, scratch, sizeof(marker)) == 0) {
        struct open_args moa = {
            .path = scratch,
            .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
            .mode = 0644,
        };
        int32_t mfd = -1;
        if (open(p, &moa, &mfd) == 0 && mfd >= 0) {
            int32_t cres = 0;
            struct fchown_args ca = {.fd = mfd, .uid = 501, .gid = 501};
            (void)fchown(p, &ca, &cres);
            struct close_args cla = {.fd = mfd};
            (void)sys_close(p, &cla, &cres);
        } else {
            ++failed;
        }
    }
    printf("enuma widgets/poster cache: cleared=%u skipped=%u failed=%u\n", cleared, skipped, failed);
}

static void
enuma_ensure_persist_dirs(proc_t p, uint64_t scratch)
{
    static const struct {
        const char *path;
        uid_t uid;
        gid_t gid;
        mode_t mode;
    } persist_dirs[] = {
        {"/private/var/Keychains", 64, 64, 0755},
        {"/private/var/preferences", 0, 0, 0755},
        {"/private/var/preferences/SystemConfiguration", 0, 0, 0755},
        {"/private/var/db", 0, 0, 0755},
        {"/private/var/db/dhcpclient", 0, 0, 0755},
    };
    unsigned created = 0, existed = 0, failed = 0;

    for (size_t i = 0; i < sizeof(persist_dirs) / sizeof(persist_dirs[0]); ++i) {
        const char *dir = persist_dirs[i].path;
        mode_t want_mode = persist_dirs[i].mode;
        int32_t result = 0;
        if (copyout(dir, scratch, strlen(dir) + 1) != 0) {
            ++failed;
            continue;
        }
        struct mkdir_args md = {.path = scratch, .mode = want_mode};
        int error = mkdir(p, &md, &result);
        const int was_exist = (error == EEXIST);
        if (error != 0 && !was_exist) {
            ++failed;
            continue;
        }
        struct open_args op = {.path = scratch, .flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW, .mode = 0};
        if (open(p, &op, &result) != 0) {
            ++failed;
            continue;
        }
        int fd = result;
        struct fchown_args owner = {.fd = fd, .uid = persist_dirs[i].uid, .gid = persist_dirs[i].gid};
        struct fchmod_args mode = {.fd = fd, .mode = want_mode};
        int chown_err = fchown(p, &owner, &result);
        int chmod_err = fchmod(p, &mode, &result);
        struct close_args cl = {.fd = fd};
        int close_err = sys_close(p, &cl, &result);
        if (chown_err || chmod_err || close_err) {
            ++failed;
            continue;
        }
        if (was_exist) {
            ++existed;
        } else {
            ++created;
        }
    }
    printf("enuma persist dirs: created=%u existed=%u failed=%u\n", created, existed, failed);
}

void enuma_first_boot_prefs_prepare(void *process, uint64_t scratch);

void
enuma_first_boot_prefs_prepare(void *process, uint64_t scratch)
{
    proc_t p = process;
    enuma_clear_stale_icons_cache(p, scratch);
    enuma_clear_stale_widgets_and_poster_cache(p, scratch);
    enuma_clear_stale_mg_cache(p, scratch);
    enuma_ensure_ls_dirs(p, scratch);
    enuma_ensure_persist_dirs(p, scratch);
    enuma_ensure_skip_setup_plists(p, scratch);
    enuma_restore_rtc_offset(p, scratch);
}
