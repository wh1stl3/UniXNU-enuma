// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <dlfcn.h>
#import <fcntl.h>
#import <stdarg.h>
#import <stdio.h>
#import <sys/stat.h>
#import <unistd.h>

@interface NSObject (EnumaLSSync)
+ (id)defaultWorkspace;
- (BOOL)applicationIsInstalled:(NSString *)bundleIdentifier;
- (BOOL)registerApplication:(NSURL *)url;
@end

@interface NSObject (UniXNUInstall)
- (BOOL)registerApplicationDictionary:(NSDictionary *)applicationDictionary;
@end

static const char *kLogPath = "/private/var/log/enuma-ls-sync.log";
static NSString *const kAppsRoot = @"/private/var/containers/Bundle/Application";
static NSString *const kDataRoot = @"/private/var/mobile/Containers/Data/Application";
static NSString *const kLegacyPrefix = @"org.unixnu.enuma.";

static FILE *openLogFile(void) {
    int fd = open(kLogPath, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0644);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return NULL;
    }
    if (st.st_size > 32768) {
        if (ftruncate(fd, 0) == 0) {
            (void)lseek(fd, 0, SEEK_SET);
        }
    }
    (void)fchmod(fd, 0644);
    FILE *f = fdopen(fd, "a");
    if (!f) {
        close(fd);
        return NULL;
    }
    return f;
}

static void logLine(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logLine(const char *fmt, ...) {
    FILE *f = openLogFile();
    if (!f) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static NSDictionary<NSString *, NSString *> *buildDataContainerMap(NSFileManager *fm) {
    NSMutableDictionary<NSString *, NSString *> *map = [NSMutableDictionary dictionary];
    NSArray<NSString *> *uuids = [fm contentsOfDirectoryAtPath:kDataRoot error:nil];
    for (NSString *uuid in uuids) {
        if ([uuid hasPrefix:@"."]) {
            continue;
        }
        NSString *dataPath = [kDataRoot stringByAppendingPathComponent:uuid];
        NSString *metaPath = [dataPath stringByAppendingPathComponent:@".com.apple.mobile_container_manager.metadata.plist"];
        NSDictionary *meta = [NSDictionary dictionaryWithContentsOfFile:metaPath];
        if (![meta isKindOfClass:[NSDictionary class]]) {
            continue;
        }
        NSString *bid = meta[@"MCMMetadataIdentifier"];
        if ([bid isKindOfClass:[NSString class]] && bid.length > 0 && !map[bid]) {
            map[bid] = dataPath;
        }
    }
    return map;
}

int main(void) {
    @autoreleasepool {
        void *cs = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
        Class wsCls = NSClassFromString(@"LSApplicationWorkspace");
        id ws = (wsCls && [wsCls respondsToSelector:@selector(defaultWorkspace)])
                    ? [wsCls defaultWorkspace]
                    : nil;
        BOOL hasIsInstalled = ws ? [ws respondsToSelector:@selector(applicationIsInstalled:)] : NO;
        BOOL hasRegDict = ws ? [ws respondsToSelector:@selector(registerApplicationDictionary:)] : NO;
        BOOL hasRegister = ws ? [ws respondsToSelector:@selector(registerApplication:)] : NO;
        logLine("startup: cs=%d ws=%d applicationIsInstalled=%d registerApplicationDictionary=%d registerApplication=%d",
                cs != NULL ? 1 : 0, ws != nil ? 1 : 0,
                hasIsInstalled ? 1 : 0, hasRegDict ? 1 : 0, hasRegister ? 1 : 0);
        if (!ws || (!hasRegDict && !hasRegister)) {
            return 1;
        }

        static const unsigned int kWaits[] = {20, 25, 30, 30, 45, 60};
        const size_t nPasses = sizeof(kWaits) / sizeof(kWaits[0]);
        NSFileManager *fm = [NSFileManager defaultManager];

        for (size_t pass = 0; pass < nPasses; ++pass) {
            sleep(kWaits[pass]);
            @autoreleasepool {
                unsigned int found = 0, installed = 0, registered = 0, pending = 0;
                NSDictionary<NSString *, NSString *> *dataContainers = buildDataContainerMap(fm);
                NSArray<NSString *> *uuids = [fm contentsOfDirectoryAtPath:kAppsRoot error:nil];
                for (NSString *uuid in uuids) {
                    if ([uuid hasPrefix:@"."]) {
                        continue;
                    }
                    NSString *container = [kAppsRoot stringByAppendingPathComponent:uuid];
                    NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:container error:nil];
                    for (NSString *item in items) {
                        if (![item hasSuffix:@".app"]) {
                            continue;
                        }
                        NSString *appPath = [container stringByAppendingPathComponent:item];
                        NSString *plistPath = [appPath stringByAppendingPathComponent:@"Info.plist"];
                        NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:plistPath];
                        if (![info isKindOfClass:[NSDictionary class]]) {
                            continue;
                        }
                        NSString *bid = info[@"CFBundleIdentifier"];
                        if (![bid isKindOfClass:[NSString class]] || bid.length == 0 ||
                            [bid hasPrefix:kLegacyPrefix]) {
                            continue;
                        }
                        ++found;
                        if (hasIsInstalled && [ws applicationIsInstalled:bid]) {
                            ++installed;
                            continue;
                        }
                        NSString *containerPath = dataContainers[bid];
                        BOOL hasContainer = (containerPath.length > 0);
                        BOOL ok = NO;
                        if (hasRegDict) {
                            NSMutableDictionary *dict = [@{
                                @"ApplicationType": @"User",
                                @"CFBundleIdentifier": bid,
                                @"Path": appPath,
                                @"IsDeletable": @YES,
                                @"CodeInfoIdentifier": bid,
                                @"SignerIdentity": @"Apple iPhone OS Application Signing",
                            } mutableCopy];
                            if (hasContainer) {
                                dict[@"Container"] = containerPath;
                            }
                            NSString *execName = info[@"CFBundleExecutable"];
                            if ([execName isKindOfClass:[NSString class]] && execName.length > 0) {
                                dict[@"CFBundleExecutable"] = execName;
                            }
                            NSString *bundleVer = info[@"CFBundleVersion"];
                            if ([bundleVer isKindOfClass:[NSString class]] && bundleVer.length > 0) {
                                dict[@"CFBundleVersion"] = bundleVer;
                            }
                            NSString *shortVer = info[@"CFBundleShortVersionString"];
                            if ([shortVer isKindOfClass:[NSString class]] && shortVer.length > 0) {
                                dict[@"CFBundleShortVersionString"] = shortVer;
                            }
                            ok = [ws registerApplicationDictionary:dict];
                            logLine("pass %zu/%zu: regdict %s %s (%s) container=%d",
                                    pass + 1, nPasses, ok ? "OK" : "fail",
                                    bid.UTF8String, item.UTF8String, hasContainer ? 1 : 0);
                        }
                        if (!ok && hasRegister) {
                            ok = [ws registerApplication:[NSURL fileURLWithPath:appPath]];
                            logLine("pass %zu/%zu: regurl %s %s (%s)",
                                    pass + 1, nPasses, ok ? "OK" : "fail",
                                    bid.UTF8String, item.UTF8String);
                        }
                        if (ok) {
                            ++registered;
                        } else {
                            ++pending;
                        }
                    }
                }
                logLine("pass %zu/%zu: found=%u installed=%u registered=%u pending=%u",
                        pass + 1, nPasses, found, installed, registered, pending);
                if (found > 0 && pending == 0) {
                    return 0;
                }
            }
        }
    }
    return 0;
}
