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
#include <sys/vnode.h>
#include <sys/uio.h>
#include <pexpert/pexpert.h>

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
        {"/private/var/mobile/Library/Caches/com.nativeadreno.metal", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/com.nativeadreno.metal/air-v3", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/com.nativeadreno.metal/pso-v1", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/com.nativeadreno.metal/pso-v2", 501, 501, 0777},
        {"/private/var/mobile/Library/Caches/com.nativeadreno.metal/nircache", 501, 501, 0777},
        {"/private/var/db/cs4k", 0, 0, 0755},
        {"/private/var/installd", 64, 64, 0755},
        {"/private/var/installd/Library", 64, 64, 0755},
        {"/private/var/installd/Library/Caches", 64, 64, 0755},
        {"/private/var/installd/Library/Caches/com.apple.mobile.installd.staging", 64, 64, 0777},
        {"/private/var/installd/Library/MobileInstallation", 64, 64, 0755},
        {"/private/var/keybags", 0, 0, 0755},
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

static int
enuma_file_matches_exact(proc_t p, uint64_t scratch, const char *path,
                         const char *want, size_t want_len)
{
    if (!path || !want || want_len == 0 || want_len > 1023) {
        return 0;
    }
    if (copyout(path, scratch, strlen(path) + 1) != 0) {
        return 0;
    }
    int32_t fd = -1;
    struct open_args oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    if (open(p, &oa, &fd) != 0 || fd < 0) {
        return 0;
    }
    struct read_args ra = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = want_len + 1};
    user_ssize_t nrd = 0;
    int rerr = read(p, &ra, &nrd);
    struct close_args cl = {.fd = fd};
    int32_t cres = 0;
    (void)sys_close(p, &cl, &cres);
    if (rerr != 0 || nrd != (user_ssize_t)want_len) {
        return 0;
    }
    static char cmp_buf[1024];
    if (copyin(scratch + 0x200, cmp_buf, want_len) != 0) {
        return 0;
    }
    return memcmp(cmp_buf, want, want_len) == 0;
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
        uid_t uid;
        gid_t gid;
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
            "<key>ForceNoBuddy</key><true/>"
            "<key>SetupDone</key><true/>"
            "<key>SetupFinishedAllSteps</key><true/>"
            "<key>SetupVersion</key><integer>27</integer>"
            "<key>UserChoseLanguage</key><true/>"
            "<key>SetupLastExit</key><date>2026-01-01T00:00:00Z</date>"
            "<key>daemonizeNeedsToRun</key><false/>"
            "</dict></plist>\n",
            1,
            0,
            501,
            501,
        },
        {
            "/private/var/root/Library/Preferences/com.apple.purplebuddy.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>ForceNoBuddy</key><true/>"
            "<key>SetupDone</key><true/>"
            "<key>SetupFinishedAllSteps</key><true/>"
            "<key>SetupVersion</key><integer>27</integer>"
            "<key>UserChoseLanguage</key><true/>"
            "<key>SetupLastExit</key><date>2026-01-01T00:00:00Z</date>"
            "<key>daemonizeNeedsToRun</key><false/>"
            "</dict></plist>\n",
            1,
            0,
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
        {
            "/private/var/mobile/Library/Preferences/com.apple.locationd.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>LocationServicesEnabledIn8.0</key><true/>"
            "</dict></plist>\n",
            0,
            0,
            501,
            501,
        },
        {
            "/private/var/root/Library/Preferences/com.apple.locationd.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>LocationServicesEnabledIn8.0</key><true/>"
            "</dict></plist>\n",
            0,
            0,
            0,
            0,
        },
        {
            "/private/var/db/timed/Library/Preferences/com.apple.timed.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>TMAutomaticTimeEnabled</key><false/>"
            "<key>TMAutomaticTimeOnlyEnabled</key><false/>"
            "<key>TMAutomaticTimeZoneEnabled</key><false/>"
            "</dict></plist>\n",
            0,
            0,
            266,
            266,
        },
        {
            "/private/var/db/timed/com.apple.timed.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>TMAutomaticTimeEnabled</key><false/>"
            "<key>TMAutomaticTimeOnlyEnabled</key><false/>"
            "<key>TMAutomaticTimeZoneEnabled</key><false/>"
            "</dict></plist>\n",
            0,
            0,
            266,
            266,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.timed.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>TMAutomaticTimeEnabled</key><false/>"
            "<key>TMAutomaticTimeOnlyEnabled</key><false/>"
            "<key>TMAutomaticTimeZoneEnabled</key><false/>"
            "</dict></plist>\n",
            0,
            0,
            501,
            501,
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.preferences.datetime.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>"
            "<key>timezoneset</key><true/>"
            "</dict></plist>\n",
            0,
            0,
            501,
            501,
        },
    };

    unsigned written_n = 0, existed_n = 0, failed_n = 0;
    for (size_t i = 0; i < sizeof(plists) / sizeof(plists[0]); ++i) {
        if (skip_migration_plist && plists[i].skip_for_staged_mig)
            continue;
        size_t total = strlen(plists[i].body);
        if (plists[i].overwrite &&
            enuma_file_matches_exact(p, scratch, plists[i].path, plists[i].body, total)) {
            ++existed_n;
            continue;
        }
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
        uid_t want_uid = plists[i].uid ? plists[i].uid : (strncmp(plists[i].path, "/private/var/root/", 18) == 0 ? 0 : 501);
        gid_t want_gid = plists[i].gid ? plists[i].gid : (strncmp(plists[i].path, "/private/var/root/", 18) == 0 ? 0 : 501);
        struct fchown_args ow = {.fd = fd, .uid = want_uid, .gid = want_gid};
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
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-mg-kb-1600x2560-v5";
    static const struct {
        const char *src;
        const char *dst;
    } stale_targets[] = {
        {
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist",
            "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist.stale",
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.MobileGestalt.plist",
            "/private/var/mobile/Library/Preferences/com.apple.MobileGestalt.plist.stale",
        },
        {
            "/private/var/mobile/Library/Preferences/com.apple.mobilegestalt.plist",
            "/private/var/mobile/Library/Preferences/com.apple.mobilegestalt.plist.stale",
        },
        {
            "/private/var/mobile/Library/Caches/com.apple.MobileGestalt.plist",
            "/private/var/mobile/Library/Caches/com.apple.MobileGestalt.plist.stale",
        },
        {
            "/private/var/mobile/Library/Caches/com.apple.keyboards",
            "/private/var/mobile/Library/Caches/com.apple.keyboards.stale",
        },
    };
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

    for (unsigned i = 0; i < (unsigned)(sizeof(stale_targets) / sizeof(stale_targets[0])); ++i) {
        size_t slen = strlen(stale_targets[i].src) + 1;
        size_t dlen = strlen(stale_targets[i].dst) + 1;
        if (slen <= 0x200 && dlen <= 0x200 &&
            copyout(stale_targets[i].src, scratch, slen) == 0 &&
            copyout(stale_targets[i].dst, scratch + 0x200, dlen) == 0) {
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

static int
enuma_readdir_names(const char *dir, char (*out)[64], unsigned cap, unsigned *found)
{
    vfs_context_t ctx = vfs_context_current();
    vnode_t vp = NULLVP;
    *found = 0;
    int error = vnode_lookup(dir, 0, &vp, ctx);
    if (error) {
        return error;
    }
    static char rdbuf[4096];
    uio_t uio = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    int eof = 0;
    while (uio && !eof && *found < cap) {
        uio_reset(uio, uio_offset(uio), UIO_SYSSPACE, UIO_READ);
        uio_addiov(uio, CAST_USER_ADDR_T(rdbuf), sizeof(rdbuf));
        int entries = 0;
        error = VNOP_READDIR(vp, uio, 0, &eof, &entries, ctx);
        if (error) {
            break;
        }
        size_t used = sizeof(rdbuf) - (size_t)uio_resid(uio);
        if (!used) {
            break;
        }
        for (size_t at = 0; at + offsetof(struct dirent, d_name) <= used && *found < cap;) {
            const struct dirent *de = (const struct dirent *)(rdbuf + at);
            if (!de->d_reclen || at + de->d_reclen > used) {
                break;
            }
            if (de->d_namlen > 0 && de->d_namlen < 64 &&
                !(de->d_namlen == 1 && de->d_name[0] == '.') &&
                !(de->d_namlen == 2 && de->d_name[0] == '.' && de->d_name[1] == '.')) {
                memcpy(out[*found], de->d_name, de->d_namlen);
                out[(*found)++][de->d_namlen] = 0;
            }
            at += de->d_reclen;
        }
    }
    if (uio) {
        uio_free(uio);
    }
    vnode_put(vp);
    return error;
}

static unsigned
enuma_unlink_if_match(proc_t p, uint64_t scratch, const char *dir, const char *const *files, unsigned nfiles, int drop_user, int drop_sys)
{
    unsigned removed = 0;
    char file_path[320];
    for (unsigned j = 0; j < nfiles; ++j) {
        const char *name = files[j];
        int is_user = (strncmp(name, "com.apple.LaunchServices-", 25) == 0);
        int is_sys = (strncmp(name, "SystemDataOnly-com.apple.LaunchServices-", 40) == 0);
        if (!((drop_user && is_user) || (drop_sys && is_sys))) {
            continue;
        }
        snprintf(file_path, sizeof(file_path), "%s/%s", dir, name);
        if (copyout(file_path, scratch + 0x200, strlen(file_path) + 1) == 0) {
            struct unlink_args ua = {.path = scratch + 0x200};
            int32_t ures = 0;
            if (unlink(p, &ua, &ures) == 0) {
                ++removed;
            }
        }
    }
    return removed;
}

static unsigned
enuma_unlink_ls_csstores_in_parent(proc_t p, uint64_t scratch, const char *parent, int drop_user, int drop_sys)
{
    static char containers[128][64];
    static char files[64][64];
    char sub_dir[256];
    unsigned ncontainers = 0;
    if (enuma_readdir_names(parent, containers, 128, &ncontainers) != 0) {
        return 0;
    }

    unsigned removed = 0;
    for (unsigned i = 0; i < ncontainers; ++i) {
        snprintf(sub_dir, sizeof(sub_dir), "%s/%s/Library/Caches", parent, containers[i]);
        unsigned nfiles = 0;
        if (enuma_readdir_names(sub_dir, files, 64, &nfiles) == 0 && nfiles > 0) {
            const char *ptrs[64];
            for (unsigned j = 0; j < nfiles; ++j) {
                ptrs[j] = files[j];
            }
            removed += enuma_unlink_if_match(p, scratch, sub_dir, ptrs, nfiles, drop_user, drop_sys);
        }
    }
    return removed;
}

static void
enuma_drop_ls_csstores_every_boot(proc_t p, uint64_t scratch, int force_drop)
{
    /* Default ls_opt=0: /Applications f_fsid & ATTR_VOL_UUID are grafted to root OS volume /
     * for non-coreservicesd callers (and APFS timestamps forwarded), so all 29 staged system apps
     * persist in .csstore across reboots without FileIDTree collision. Pass ls-store=1 to force drop. */
    uint32_t ls_opt = 0;
    (void)PE_parse_boot_argn("ls-store", &ls_opt, sizeof(ls_opt));
    if (ls_opt == 0 && !force_drop) {
        printf("enuma ls-store-drop: skip (boot-arg)\n");
        return;
    }
    const int drop_user = 1;
    const int drop_sys = 0;
    unsigned removed = 0;
    removed += enuma_unlink_ls_csstores_in_parent(p, scratch, "/private/var/mobile/Containers/Data/InternalDaemon", drop_user, drop_sys);
    removed += enuma_unlink_ls_csstores_in_parent(p, scratch, "/private/var/containers/Data/InternalDaemon", drop_user, drop_sys);

    printf("enuma ls-store-drop: removed=%u%s\n", removed, (ls_opt == 0 && force_drop) ? " (forced-after-purge)" : "");
}

static int
enuma_buf_contains_ascii(const char *buf, size_t buf_len, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || buf_len < nlen) {
        return 0;
    }
    for (size_t i = 0; i + nlen <= buf_len; ++i) {
        if (buf[i] == needle[0] && memcmp(buf + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static int
enuma_is_legacy_sideload_app_name(const char *name)
{
    return strcmp(name, "IPAInstaller.app") == 0 ||
           strcmp(name, "EnumaAppSyncTest.app") == 0 ||
           strcmp(name, "AppSyncTest.app") == 0;
}

static int
enuma_is_legacy_sideload_bid_in_plist(proc_t p, uint64_t scratch, const char *plist_path)
{
    size_t plen = strlen(plist_path) + 1;
    if (plen > 512 || copyout(plist_path, scratch, plen) != 0) {
        return 0;
    }
    struct open_args oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &oa, &fd) != 0 || fd < 0) {
        return 0;
    }
    struct read_args ra = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = 4096};
    user_ssize_t nrd = 0;
    int rerr = read(p, &ra, &nrd);
    struct close_args cl = {.fd = fd};
    int32_t cres = 0;
    (void)sys_close(p, &cl, &cres);
    if (rerr != 0 || nrd <= 0 || nrd > 4096) {
        return 0;
    }
    static char buf[4096];
    if (copyin(scratch + 0x200, buf, (size_t)nrd) != 0) {
        return 0;
    }
    /* Strict allowlist only — never match broad "org.unixnu.enuma." (Audio HAL uses org.unixnu.enuma.audio.driver). */
    return enuma_buf_contains_ascii(buf, (size_t)nrd, "org.unixnu.enuma.ipainstaller") ||
           enuma_buf_contains_ascii(buf, (size_t)nrd, "org.unixnu.enuma.appsynctest");
}

static int
enuma_rm_tree_bounded(proc_t p, uint64_t scratch, const char *path, int depth)
{
    if (depth > 12) {
        return ELOOP;
    }
    vfs_context_t ctx = vfs_context_current();
    vnode_t vp = NULLVP;
    int err = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        return err ? err : ENOENT;
    }
    int is_dir = vnode_isdir(vp);
    if (!is_dir) {
        vnode_put(vp);
        size_t plen = strlen(path) + 1;
        if (plen > 512 || copyout(path, scratch, plen) != 0) {
            return ENAMETOOLONG;
        }
        struct unlink_args ua = {.path = scratch};
        int32_t ures = 0;
        return unlink(p, &ua, &ures);
    }

    /* Single-threaded PID 1 context: index static buffers by depth (0..12) to stay well
     * inside the 16 KiB arm64 kernel stack. Cap 128 entries per level. */
    static char s_names[13][128][64];
    static char s_rdbuf[2048];
    static char s_child[13][512];
    char (*names)[64] = s_names[depth];
    unsigned found = 0;
    uio_t uio = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    int eof = 0;
    int rd_err = 0;
    while (uio && !eof && found < 128) {
        uio_reset(uio, uio_offset(uio), UIO_SYSSPACE, UIO_READ);
        uio_addiov(uio, CAST_USER_ADDR_T(s_rdbuf), sizeof(s_rdbuf));
        int entries = 0;
        rd_err = VNOP_READDIR(vp, uio, 0, &eof, &entries, ctx);
        if (rd_err != 0) {
            break;
        }
        size_t used = sizeof(s_rdbuf) - (size_t)uio_resid(uio);
        if (used == 0) {
            break;
        }
        for (size_t at = 0; at + offsetof(struct dirent, d_name) <= used && found < 128;) {
            const struct dirent *de = (const struct dirent *)(s_rdbuf + at);
            if (!de->d_reclen || at + de->d_reclen > used) {
                break;
            }
            if (de->d_namlen > 0 && de->d_namlen < 64 &&
                !(de->d_namlen == 1 && de->d_name[0] == '.') &&
                !(de->d_namlen == 2 && de->d_name[0] == '.' && de->d_name[1] == '.')) {
                memcpy(names[found], de->d_name, de->d_namlen);
                names[found++][de->d_namlen] = '\0';
            }
            at += de->d_reclen;
        }
    }
    if (uio) {
        uio_free(uio);
    }
    vnode_put(vp);
    if (rd_err != 0) {
        return rd_err;
    }

    char *child = s_child[depth];
    for (unsigned i = 0; i < found; ++i) {
        int n = snprintf(child, 512, "%s/%s", path, names[i]);
        if (n <= 0 || n >= 512) {
            continue;
        }
        (void)enuma_rm_tree_bounded(p, scratch, child, depth + 1);
    }

    size_t plen = strlen(path) + 1;
    if (plen > 512 || copyout(path, scratch, plen) != 0) {
        return ENAMETOOLONG;
    }
    struct rmdir_args ra = {.path = scratch};
    int32_t rres = 0;
    return rmdir(p, &ra, &rres);
}

static void
enuma_purge_legacy_sideload_apps(proc_t p, uint64_t scratch, int *out_purged)
{
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-purge-sideload-v1";
    static const char *const staged_apps[] = {
        "/private/var/staged_system_apps/IPAInstaller.app",
        "/private/var/staged_system_apps/EnumaAppSyncTest.app",
        "/private/var/staged_system_apps/AppSyncTest.app",
    };
    static const char *const data_roots[] = {
        "/private/var/mobile/Containers/Data/Application",
        "/private/var/containers/Data/Application",
    };
    if (out_purged) {
        *out_purged = 0;
    }

    if (copyout(marker, scratch, sizeof(marker)) != 0) {
        return;
    }
    struct open_args check_oa = {.path = scratch, .flags = O_RDONLY | O_NOFOLLOW, .mode = 0};
    int32_t fd = -1;
    if (open(p, &check_oa, &fd) == 0 && fd >= 0) {
        struct close_args cla = {.fd = fd};
        int32_t cres = 0;
        (void)sys_close(p, &cla, &cres);
        return;
    }

    unsigned purged_staged = 0, purged_bundle = 0, purged_data = 0;
    for (size_t i = 0; i < sizeof(staged_apps) / sizeof(staged_apps[0]); ++i) {
        if (enuma_rm_tree_bounded(p, scratch, staged_apps[i], 0) == 0) {
            ++purged_staged;
        }
    }

    static char uuids[256][64];
    static char children[32][64];
    static const char bundle_root[] = "/private/var/containers/Bundle/Application";
    unsigned nuuids = 0;
    if (enuma_readdir_names(bundle_root, uuids, 256, &nuuids) == 0) {
        char udir[256];
        char plist_path[384];
        for (unsigned i = 0; i < nuuids; ++i) {
            snprintf(udir, sizeof(udir), "%s/%s", bundle_root, uuids[i]);
            unsigned nch = 0;
            if (enuma_readdir_names(udir, children, 32, &nch) != 0) {
                continue;
            }
            int hit = 0;
            for (unsigned j = 0; j < nch; ++j) {
                if (enuma_is_legacy_sideload_app_name(children[j])) {
                    hit = 1;
                    break;
                }
                size_t clen = strlen(children[j]);
                if (clen > 4 && strcmp(children[j] + clen - 4, ".app") == 0) {
                    snprintf(plist_path, sizeof(plist_path), "%s/%s/Info.plist", udir, children[j]);
                    if (enuma_is_legacy_sideload_bid_in_plist(p, scratch, plist_path)) {
                        hit = 1;
                        break;
                    }
                }
            }
            if (hit && enuma_rm_tree_bounded(p, scratch, udir, 0) == 0) {
                ++purged_bundle;
            }
        }
    }

    for (size_t r = 0; r < sizeof(data_roots) / sizeof(data_roots[0]); ++r) {
        unsigned nd = 0;
        if (enuma_readdir_names(data_roots[r], uuids, 256, &nd) != 0) {
            continue;
        }
        char ddir[256];
        char meta_path[384];
        for (unsigned i = 0; i < nd; ++i) {
            snprintf(ddir, sizeof(ddir), "%s/%s", data_roots[r], uuids[i]);
            snprintf(meta_path, sizeof(meta_path), "%s/.com.apple.mobile_container_manager.metadata.plist", ddir);
            if (enuma_is_legacy_sideload_bid_in_plist(p, scratch, meta_path) &&
                enuma_rm_tree_bounded(p, scratch, ddir, 0) == 0) {
                ++purged_data;
            }
        }
    }

    /* Ensure SpringBoard dir exists and write one-shot marker. */
    if (copyout(sb_dir, scratch, sizeof(sb_dir)) == 0) {
        struct mkdir_args md = {.path = scratch, .mode = 0755};
        int32_t mres = 0;
        (void)mkdir(p, &md, &mres);
    }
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
            struct fsync_args sa = {.fd = mfd};
            (void)fsync(p, &sa, &cres);
            struct close_args cla = {.fd = mfd};
            (void)sys_close(p, &cla, &cres);
        }
    }

    if (out_purged) {
        *out_purged = (int)(purged_staged + purged_bundle + purged_data);
    }
    printf("enuma sideload-purge: staged=%u bundle=%u data=%u\n", purged_staged, purged_bundle, purged_data);
}

static void
enuma_clear_stale_widgets_and_poster_cache(proc_t p, uint64_t scratch)
{
    static const char sb_dir[] = "/private/var/mobile/Library/SpringBoard";
    static const char marker[] = "/private/var/mobile/Library/SpringBoard/.enuma-widgets-v7";
    static const struct {
        const char *src;
        const char *dst;
    } moves[] = {
        {
            "/private/var/mobile/Library/Caches/com.apple.chronod",
            "/private/var/mobile/Library/Caches/com.apple.chronod.stale-w7",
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
        {"/private/var/hakios_sapd", 501, 501, 0755},
        {"/private/var/mobile/Library/ApplePushService", 501, 501, 0755},
        {"/private/var/hakios", 0, 0, 0755},
        {"/private/var/hakios/fairplay", 0, 0, 0700},
        {"/private/var/root", 0, 0, 0755},
        {"/private/var/root/Library", 0, 0, 0755},
        {"/private/var/root/Library/Preferences", 0, 0, 0755},
        {"/private/var/root/Library/Caches", 0, 0, 0755},
        {"/private/var/root/Library/Caches/locationd", 0, 0, 0755},
        {"/private/var/db/locationd", 0, 0, 0755},
        {"/private/var/db/timed", 266, 266, 0755},
        {"/private/var/db/timed/Library", 266, 266, 0755},
        {"/private/var/db/timed/Library/Preferences", 266, 266, 0755},
        {"/private/var/db/timezone", 0, 0, 0755},
        {"/private/var/mobile/Library/locationd", 501, 501, 0755},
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
        if (error == EEXIST) {
            ++existed;
            continue;
        }
        if (error != 0) {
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
        ++created;
    }
    printf("enuma persist dirs: created=%u existed=%u failed=%u\n", created, existed, failed);
}

static void
enuma_ensure_hakios_config(proc_t p, uint64_t scratch)
{
    static const char kUrlPath[] = "/private/var/hakios_sapd/anisette_url.txt";
    static const char kUrlData[] = "http://127.0.0.1:6969\n";
    int32_t result = 0;

    if (!enuma_file_matches_exact(p, scratch, kUrlPath, kUrlData, sizeof(kUrlData) - 1) &&
        copyout(kUrlPath, scratch, sizeof(kUrlPath)) == 0) {
        struct open_args op = {
            .path = scratch,
            .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
            .mode = 0644,
        };
        if (open(p, &op, &result) == 0) {
            int fd = result;
            uint64_t data_addr = scratch + 256;
            if (copyout(kUrlData, data_addr, sizeof(kUrlData) - 1) == 0) {
                user_ssize_t written = 0;
                struct write_args wa = {.fd = fd, .cbuf = data_addr, .nbyte = sizeof(kUrlData) - 1};
                (void)write(p, &wa, &written);
            }
            struct fchown_args ca = {.fd = fd, .uid = 501, .gid = 501};
            (void)fchown(p, &ca, &result);
            struct fchmod_args ma = {.fd = fd, .mode = 0644};
            (void)fchmod(p, &ma, &result);
            struct close_args cl = {.fd = fd};
            (void)sys_close(p, &cl, &result);
        }
    }

    /* Clear any stale LAN nac_signer.conf (e.g. dead 192.168.1.2:19837) so accountsd
     * never blocks 25s in SYN_SENT during Apple Music / Store requests. */
    static const char kNacPath[] = "/private/var/hakios_sapd/nac_signer.conf";
    static const char kNacData[] = "enabled=0\n";
    if (!enuma_file_matches_exact(p, scratch, kNacPath, kNacData, sizeof(kNacData) - 1) &&
        copyout(kNacPath, scratch, sizeof(kNacPath)) == 0) {
        struct open_args nop = {
            .path = scratch,
            .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
            .mode = 0644,
        };
        if (open(p, &nop, &result) == 0) {
            int nfd = result;
            uint64_t ndata = scratch + 256;
            if (copyout(kNacData, ndata, sizeof(kNacData) - 1) == 0) {
                user_ssize_t written = 0;
                struct write_args nwa = {.fd = nfd, .cbuf = ndata, .nbyte = sizeof(kNacData) - 1};
                (void)write(p, &nwa, &written);
            }
            struct fchown_args nca = {.fd = nfd, .uid = 501, .gid = 501};
            (void)fchown(p, &nca, &result);
            struct fchmod_args nma = {.fd = nfd, .mode = 0644};
            (void)fchmod(p, &nma, &result);
            struct close_args ncl = {.fd = nfd};
            (void)sys_close(p, &ncl, &result);
        }
    }
}

static void
enuma_ensure_timezone_link(proc_t p, uint64_t scratch)
{
    static const char kTarget[] = "/var/db/timezone/zoneinfo/Asia/Shanghai";
    static const char kLink[] = "/private/var/db/timezone/localtime";
    int32_t result = 0;

    if (copyout(kTarget, scratch, sizeof(kTarget)) != 0 ||
        copyout(kLink, scratch + 0x200, sizeof(kLink)) != 0) {
        return;
    }
    struct symlink_args sa = {.path = scratch, .link = scratch + 0x200};
    int err = symlink(p, &sa, &result);
    printf("enuma timezone link: err=%d\n", err);
}

static void
enuma_handle_passcode_reset(proc_t p, uint64_t scratch)
{
    uint32_t reset = 0u;
    if (!PE_parse_boot_argn("enuma-passcode-reset", &reset, sizeof(reset)) || reset == 0u) {
        return;
    }
    /* HARD SAFETY INVARIANT: only remove passcode/keybag & biometric index files.
     * NEVER touch /private/var/Keychains/* so existing Apple ID / app credentials stay intact. */
    static const char *const k_targets[] = {
        "/private/var/keybags/systembag.kb",
        "/private/var/enuma/fingerprint/protected_config.plist",
    };
    unsigned unlinked = 0u, missing = 0u;
    for (size_t i = 0; i < sizeof(k_targets) / sizeof(k_targets[0]); ++i) {
        const char *path = k_targets[i];
        size_t len = strlen(path) + 1u;
        int32_t result = 0;
        if (copyout(path, scratch, len) != 0) {
            continue;
        }
        struct unlink_args ua = {.path = scratch};
        int err = unlink(p, &ua, &result);
        if (err == 0) {
            ++unlinked;
        } else if (err == ENOENT) {
            ++missing;
        }
    }
    printf("enuma passcode-reset: unlinked=%u missing=%u (Keychains preserved)\n",
           unlinked, missing);
}

void enuma_first_boot_prefs_prepare(void *process, uint64_t scratch);

void
enuma_first_boot_prefs_prepare(void *process, uint64_t scratch)
{
    proc_t p = process;
    int purged = 0;
    enuma_handle_passcode_reset(p, scratch);
    enuma_purge_legacy_sideload_apps(p, scratch, &purged);
    enuma_drop_ls_csstores_every_boot(p, scratch, purged > 0);
    enuma_clear_stale_icons_cache(p, scratch);
    enuma_clear_stale_widgets_and_poster_cache(p, scratch);
    enuma_clear_stale_mg_cache(p, scratch);
    enuma_ensure_ls_dirs(p, scratch);
    enuma_ensure_persist_dirs(p, scratch);
    enuma_ensure_timezone_link(p, scratch);
    enuma_ensure_hakios_config(p, scratch);
    enuma_ensure_skip_setup_plists(p, scratch);
    enuma_restore_rtc_offset(p, scratch);
    {
        extern void enuma_boot_timing_mark_now(unsigned id);
        enuma_boot_timing_mark_now(7u /* ENUMA_BM_FIRSTBOOT_PREFS */);
    }
}
