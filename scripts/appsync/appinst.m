// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from UniXNU-upstream/scripts/appsync/appinst.m
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <unistd.h>
#import <stdarg.h>

@interface NSObject (UniXNUInstall)
+ (id)defaultWorkspace;
- (BOOL)installApplication:(NSURL *)url withOptions:(NSDictionary *)options error:(NSError **)error;
- (BOOL)registerApplication:(NSURL *)url;
@end

static void logLine(const char *fmt, ...) {
    FILE *f = fopen("/private/var/log/unixnu-appinst.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

static BOOL installFileWithRetries(id workspace, NSString *filePath, NSString *bundleId, int attempts) {
    for (int i = 0; i < attempts; ++i) {
        NSError *error = nil;
        logLine("calling installApplication (%s) attempt %d/%d",
                bundleId ? bundleId.UTF8String : "auto", i + 1, attempts);
        BOOL ok = [workspace installApplication:[NSURL fileURLWithPath:filePath]
            withOptions:bundleId ? @{@"CFBundleIdentifier": bundleId, @"ApplicationType": @"User"} :
                @{@"ApplicationType": @"User"} error:&error];
        if (ok) {
            logLine("install OK (%s) on attempt %d", bundleId ? bundleId.UTF8String : "auto", i + 1);
            return YES;
        }
        logLine("attempt %d/%d fail (%s): %s", i + 1, attempts,
                bundleId ? bundleId.UTF8String : "auto", error.description.UTF8String);
        if (i + 1 < attempts) sleep(2);
    }
    return NO;
}

static int runBootSync(id workspace, const char *defaultBid, const char *defaultIpaPath) {
    logLine("start --boot-sync default=%s ipa=%s", defaultBid, defaultIpaPath);
    logLine("sleeping 3s for system services...");
    sleep(3);

    NSFileManager *files = NSFileManager.defaultManager;
    NSString *appsRoot = @"/private/var/containers/Bundle/Application";
    NSArray<NSString *> *uuids = [files contentsOfDirectoryAtPath:appsRoot error:nil];
    BOOL foundDefault = NO;
    BOOL canReg = [workspace respondsToSelector:@selector(registerApplication:)];
    logLine("boot-sync scanning %lu containers (registerApplication=%d)",
            (unsigned long)uuids.count, canReg ? 1 : 0);

    for (NSString *uuid in uuids) {
        if ([uuid hasPrefix:@"."]) continue;
        NSString *container = [appsRoot stringByAppendingPathComponent:uuid];
        NSArray<NSString *> *items = [files contentsOfDirectoryAtPath:container error:nil];
        for (NSString *item in items) {
            if (![item hasSuffix:@".app"]) continue;
            NSString *appPath = [container stringByAppendingPathComponent:item];
            NSString *plistPath = [appPath stringByAppendingPathComponent:@"Info.plist"];
            NSDictionary *plist = [NSDictionary dictionaryWithContentsOfFile:plistPath];
            NSString *bid = plist[@"CFBundleIdentifier"];
            if (![bid isKindOfClass:[NSString class]] || bid.length == 0) continue;
            if ([bid isEqualToString:@(defaultBid)]) foundDefault = YES;

            if (canReg && [workspace registerApplication:[NSURL fileURLWithPath:appPath]]) {
                logLine("boot-sync registerApplication OK: %s (%s)", bid.UTF8String, item.UTF8String);
                continue;
            }
            NSString *tmpDir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
            NSError *err = nil;
            if ([files createDirectoryAtPath:tmpDir withIntermediateDirectories:YES
                attributes:@{NSFilePosixPermissions: @0755} error:&err]) {
                NSString *tmpApp = [tmpDir stringByAppendingPathComponent:item];
                if ([files copyItemAtPath:appPath toPath:tmpApp error:&err]) {
                    (void)installFileWithRetries(workspace, tmpApp, bid, 30);
                } else {
                    logLine("boot-sync copy failed (%s): %s", bid.UTF8String, err.description.UTF8String);
                }
                [files removeItemAtPath:tmpDir error:nil];
            }
        }
    }

    if (!foundDefault && defaultIpaPath && access(defaultIpaPath, R_OK) == 0) {
        NSString *tmpDir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        NSError *err = nil;
        if ([files createDirectoryAtPath:tmpDir withIntermediateDirectories:YES
            attributes:@{NSFilePosixPermissions: @0755} error:&err]) {
            NSString *copy = [tmpDir stringByAppendingPathComponent:@"install.ipa"];
            if ([files copyItemAtPath:@(defaultIpaPath) toPath:copy error:&err]) {
                [files setAttributes:@{NSFilePosixPermissions: @0644} ofItemAtPath:copy error:NULL];
                (void)installFileWithRetries(workspace, copy, @(defaultBid), 20);
            }
            [files removeItemAtPath:tmpDir error:nil];
        }
    }
    logLine("boot-sync done");
    return 0;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc == 4 && strcmp(argv[1], "--boot-sync") == 0) {
            dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
            Class cls = objc_getClass("LSApplicationWorkspace");
            if (![cls respondsToSelector:@selector(defaultWorkspace)]) { logLine("no defaultWorkspace"); return 3; }
            id workspace = [cls defaultWorkspace];
            if (![workspace respondsToSelector:@selector(installApplication:withOptions:error:)]) { logLine("no installApplication"); return 3; }
            return runBootSync(workspace, argv[2], argv[3]);
        }
        const char *marker = NULL;
        const char *bundleId = NULL;
        const char *ipaPath = NULL;
        if (argc == 5 && strcmp(argv[1], "--once") == 0) {
            marker = argv[2];
            bundleId = argv[3];
            ipaPath = argv[4];
            logLine("start --once marker=%s ipa=%s", marker, ipaPath);
            if (access(marker, F_OK) == 0) {
                logLine("marker exists, exiting 0");
                return 0;
            }
        } else if (argc == 2) {
            ipaPath = argv[1];
        } else if (argc == 3) {
            bundleId = argv[1];
            ipaPath = argv[2];
        } else {
            fprintf(stderr, "usage: unixnu-appinst [BUNDLE_ID] FILE.ipa\n");
            return 2;
        }
        dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        Class cls = objc_getClass("LSApplicationWorkspace");
        if (![cls respondsToSelector:@selector(defaultWorkspace)]) { logLine("no defaultWorkspace"); return 3; }
        id workspace = [cls defaultWorkspace];
        if (![workspace respondsToSelector:@selector(installApplication:withOptions:error:)]) { logLine("no installApplication"); return 3; }
        NSFileManager *files = NSFileManager.defaultManager;
        NSString *directory = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        NSError *error = nil;
        if (![files createDirectoryAtPath:directory withIntermediateDirectories:YES
            attributes:@{NSFilePosixPermissions: @0755} error:&error]) {
            logLine("mkdir failed: %s", error.description.UTF8String);
            return 4;
        }
        NSString *copy = [directory stringByAppendingPathComponent:@"install.ipa"];
        BOOL installed = NO;
        @try {
            if ([files copyItemAtPath:@(ipaPath) toPath:copy error:&error]) {
                [files setAttributes:@{NSFilePosixPermissions: @0644} ofItemAtPath:copy error:NULL];
                if (marker) {
                    logLine("sleeping 150s for system services...");
                    sleep(150);
                }
                int attempts = marker ? 20 : 1;
                for (int i = 0; i < attempts; ++i) {
                    error = nil;
                    logLine("calling installApplication attempt %d/%d", i + 1, attempts);
                    installed = [workspace installApplication:[NSURL fileURLWithPath:copy]
                        withOptions:bundleId ? @{@"CFBundleIdentifier": @(bundleId), @"ApplicationType": @"User"} :
                            @{@"ApplicationType": @"User"} error:&error];
                    if (installed) {
                        logLine("install OK on attempt %d", i + 1);
                        break;
                    }
                    logLine("attempt %d/%d fail: %s", i + 1, attempts, error.description.UTF8String);
                    if (i + 1 < attempts) sleep(5);
                }
            } else {
                logLine("copy failed: %s", error.description.UTF8String);
            }
            if (installed && marker) {
                [@"" writeToFile:@(marker) atomically:YES encoding:NSUTF8StringEncoding error:NULL];
            }
            if (!installed) NSLog(@"Install failed: %@", error);
        } @catch (NSException *exception) {
            logLine("exception: %s", exception.description.UTF8String);
            NSLog(@"Install exception: %@", exception);
        } @finally {
            [files removeItemAtPath:directory error:NULL];
        }
        return installed ? 0 : 1;
    }
}
