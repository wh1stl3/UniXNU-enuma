// SPDX-License-Identifier: GPL-3.0-or-later
// Native UIKit on-device IPA installer for enuma (reuses UniXNU appinst LSApplicationWorkspace path).
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <zlib.h>

static NSString *extractBundleIDFromIPA(NSString *ipaPath) {
    NSData *data = [NSData dataWithContentsOfFile:ipaPath options:NSDataReadingMappedIfSafe error:nil];
    if (data.length < 22) return nil;
    const uint8_t *b = (const uint8_t *)data.bytes;
    NSUInteger len = data.length;
    NSUInteger minOff = len > 65557 ? len - 65557 : 0;
    NSUInteger eocd = NSNotFound;
    for (NSUInteger i = len - 22; ; --i) {
        if (b[i] == 0x50 && b[i+1] == 0x4b && b[i+2] == 0x05 && b[i+3] == 0x06) { eocd = i; break; }
        if (i == minOff) break;
    }
    if (eocd == NSNotFound) return nil;
    uint32_t cdSize = *(const uint32_t *)(b + eocd + 12);
    uint32_t cdOff = *(const uint32_t *)(b + eocd + 16);
    if ((uint64_t)cdOff + cdSize > len) return nil;
    uint32_t pos = cdOff;
    while (pos + 46 <= cdOff + cdSize) {
        if (b[pos] != 0x50 || b[pos+1] != 0x4b || b[pos+2] != 0x01 || b[pos+3] != 0x02) break;
        uint16_t method = *(const uint16_t *)(b + pos + 10);
        uint32_t compSz = *(const uint32_t *)(b + pos + 20);
        uint32_t uncompSz = *(const uint32_t *)(b + pos + 24);
        uint16_t nLen = *(const uint16_t *)(b + pos + 28);
        uint16_t xLen = *(const uint16_t *)(b + pos + 30);
        uint16_t cLen = *(const uint16_t *)(b + pos + 32);
        uint32_t lhOff = *(const uint32_t *)(b + pos + 42);
        if (pos + 46 + nLen > cdOff + cdSize) break;
        NSString *name = [[NSString alloc] initWithBytes:b + pos + 46 length:nLen encoding:NSUTF8StringEncoding];
        pos += 46 + nLen + xLen + cLen;
        NSArray<NSString *> *parts = [name pathComponents];
        if (parts.count == 3 && [parts[0] isEqualToString:@"Payload"] &&
            [parts[1] hasSuffix:@".app"] && [parts[2] isEqualToString:@"Info.plist"]) {
            if (lhOff + 30 > len) continue;
            uint16_t ln = *(const uint16_t *)(b + lhOff + 26);
            uint16_t lx = *(const uint16_t *)(b + lhOff + 28);
            uint64_t dOff = (uint64_t)lhOff + 30 + ln + lx;
            if (dOff + compSz > len || uncompSz > 4 * 1024 * 1024) continue;
            NSData *plistData = nil;
            if (method == 0) {
                plistData = [NSData dataWithBytes:b + dOff length:compSz];
            } else if (method == 8) {
                NSMutableData *out = [NSMutableData dataWithLength:uncompSz];
                z_stream zs = {0};
                zs.next_in = (Bytef *)(b + dOff);
                zs.avail_in = compSz;
                zs.next_out = (Bytef *)out.mutableBytes;
                zs.avail_out = uncompSz;
                if (inflateInit2(&zs, -MAX_WBITS) == Z_OK) {
                    if (inflate(&zs, Z_FINISH) == Z_STREAM_END) {
                        out.length = zs.total_out;
                        plistData = out;
                    }
                    inflateEnd(&zs);
                }
            }
            if (plistData) {
                id obj = [NSPropertyListSerialization propertyListWithData:plistData options:0 format:NULL error:nil];
                if ([obj isKindOfClass:[NSDictionary class]]) {
                    id bid = obj[@"CFBundleIdentifier"];
                    if ([bid isKindOfClass:[NSString class]] && [bid length] > 0) return bid;
                }
            }
        }
    }
    return nil;
}

@interface NSObject (UniXNUInstall)
+ (id)defaultWorkspace;
- (BOOL)installApplication:(NSURL *)url withOptions:(NSDictionary *)options error:(NSError **)error;
@end

@interface IPAInstallerViewController : UIViewController <UIDocumentPickerDelegate>
@property (nonatomic, strong) UILabel *statusLabel;
@property (nonatomic, strong) UIButton *pickButton;
@property (nonatomic, strong) UIActivityIndicatorView *spinner;
@property (nonatomic, strong) UITextView *logView;
@property (nonatomic, assign) BOOL installing;
- (void)installIPAAtURL:(NSURL *)url securityScoped:(BOOL)scoped;
@end

@implementation IPAInstallerViewController

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor systemBackgroundColor];

    UILabel *title = [[UILabel alloc] init];
    title.translatesAutoresizingMaskIntoConstraints = NO;
    title.text = @"IPAInstaller (enuma AppSync)";
    title.font = [UIFont boldSystemFontOfSize:24.0];
    title.textAlignment = NSTextAlignmentCenter;

    self.statusLabel = [[UILabel alloc] init];
    self.statusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    self.statusLabel.text = @"选择已解密的 .ipa 文件即可在机内自动 4 KiB 重签并安装";
    self.statusLabel.font = [UIFont systemFontOfSize:15.0];
    self.statusLabel.textColor = [UIColor secondaryLabelColor];
    self.statusLabel.numberOfLines = 0;
    self.statusLabel.textAlignment = NSTextAlignmentCenter;

    self.pickButton = [UIButton buttonWithType:UIButtonTypeSystem];
    self.pickButton.translatesAutoresizingMaskIntoConstraints = NO;
    self.pickButton.backgroundColor = [UIColor systemBlueColor];
    [self.pickButton setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    [self.pickButton setTitle:@"从「文件」选择 .ipa 安装" forState:UIControlStateNormal];
    self.pickButton.titleLabel.font = [UIFont systemFontOfSize:17.0 weight:UIFontWeightSemibold];
    self.pickButton.layer.cornerRadius = 12.0;
    [self.pickButton addTarget:self action:@selector(pickTapped:) forControlEvents:UIControlEventTouchUpInside];

    self.spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleLarge];
    self.spinner.translatesAutoresizingMaskIntoConstraints = NO;
    self.spinner.hidesWhenStopped = YES;

    self.logView = [[UITextView alloc] init];
    self.logView.translatesAutoresizingMaskIntoConstraints = NO;
    self.logView.editable = NO;
    self.logView.font = [UIFont monospacedSystemFontOfSize:13.0 weight:UIFontWeightRegular];
    self.logView.backgroundColor = [UIColor secondarySystemBackgroundColor];
    self.logView.layer.cornerRadius = 10.0;
    self.logView.text = @"[ready] 支持从本机文件选择，或从 Safari /「文件」共享打开 .ipa。\n";

    [self.view addSubview:title];
    [self.view addSubview:self.statusLabel];
    [self.view addSubview:self.pickButton];
    [self.view addSubview:self.spinner];
    [self.view addSubview:self.logView];

    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [title.topAnchor constraintEqualToAnchor:safe.topAnchor constant:28.0],
        [title.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24.0],
        [title.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24.0],

        [self.statusLabel.topAnchor constraintEqualToAnchor:title.bottomAnchor constant:10.0],
        [self.statusLabel.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24.0],
        [self.statusLabel.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24.0],

        [self.pickButton.topAnchor constraintEqualToAnchor:self.statusLabel.bottomAnchor constant:22.0],
        [self.pickButton.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [self.pickButton.widthAnchor constraintEqualToConstant:280.0],
        [self.pickButton.heightAnchor constraintEqualToConstant:50.0],

        [self.spinner.topAnchor constraintEqualToAnchor:self.pickButton.bottomAnchor constant:16.0],
        [self.spinner.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],

        [self.logView.topAnchor constraintEqualToAnchor:self.spinner.bottomAnchor constant:16.0],
        [self.logView.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24.0],
        [self.logView.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24.0],
        [self.logView.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-24.0],
    ]];
}

- (void)appendLog:(NSString *)line {
    dispatch_async(dispatch_get_main_queue(), ^{
        self.logView.text = [self.logView.text stringByAppendingFormat:@"%@\n", line];
        NSRange end = NSMakeRange(self.logView.text.length, 0);
        [self.logView scrollRangeToVisible:end];
    });
}

- (void)pickTapped:(id)sender {
    (void)sender;
    if (self.installing) return;
    UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
    picker.delegate = self;
    picker.allowsMultipleSelection = NO;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    (void)controller;
    NSURL *url = urls.firstObject;
    if (url) {
        [self installIPAAtURL:url securityScoped:NO];
    }
}

- (void)installIPAAtURL:(NSURL *)url securityScoped:(BOOL)scoped {
    if (self.installing) {
        [self appendLog:@"[busy] 正在安装其他包，请稍候"];
        return;
    }
    self.installing = YES;
    self.pickButton.enabled = NO;
    self.statusLabel.text = [NSString stringWithFormat:@"正在安装: %@", url.lastPathComponent];
    [self.spinner startAnimating];
    [self appendLog:[NSString stringWithFormat:@"[start] %@", url.path]];

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        BOOL accessed = scoped ? [url startAccessingSecurityScopedResource] : NO;
        NSFileManager *files = NSFileManager.defaultManager;
        NSString *tempDir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        NSError *error = nil;
        BOOL ok = NO;
        @try {
            if (![files createDirectoryAtPath:tempDir withIntermediateDirectories:YES
                                   attributes:@{NSFilePosixPermissions: @0755} error:&error]) {
                [self appendLog:[NSString stringWithFormat:@"[error] mkdir: %@", error.localizedDescription]];
                return;
            }
            NSString *copyPath = [tempDir stringByAppendingPathComponent:@"install.ipa"];
            if (![files copyItemAtURL:url toURL:[NSURL fileURLWithPath:copyPath] error:&error]) {
                [self appendLog:[NSString stringWithFormat:@"[error] copy: %@", error.localizedDescription]];
                return;
            }
            NSString *bundleID = extractBundleIDFromIPA(copyPath);
            [self appendLog:[NSString stringWithFormat:@"[installd] BundleID=%@ 调用 LSApplicationWorkspace 安装中...", bundleID ?: @"(unknown)"]];
            dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
            Class cls = objc_getClass("LSApplicationWorkspace");
            id workspace = [cls respondsToSelector:@selector(defaultWorkspace)] ? [cls defaultWorkspace] : nil;
            if (!workspace || ![workspace respondsToSelector:@selector(installApplication:withOptions:error:)]) {
                [self appendLog:@"[error] LSApplicationWorkspace 不可用"];
                return;
            }
            NSDictionary *opts = bundleID
                ? @{@"CFBundleIdentifier": bundleID, @"ApplicationType": @"User"}
                : @{@"ApplicationType": @"User"};
            ok = [workspace installApplication:[NSURL fileURLWithPath:copyPath]
                                   withOptions:opts
                                         error:&error];
            if (ok) {
                [self appendLog:[NSString stringWithFormat:@"[ok] 安装成功: %@", url.lastPathComponent]];
            } else {
                [self appendLog:[NSString stringWithFormat:@"[fail] %@", error ?: @"未知错误"]];
            }
        } @catch (NSException *ex) {
            [self appendLog:[NSString stringWithFormat:@"[exception] %@", ex]];
        } @finally {
            [files removeItemAtPath:tempDir error:NULL];
            if (accessed) [url stopAccessingSecurityScopedResource];
            dispatch_async(dispatch_get_main_queue(), ^{
                self.installing = NO;
                self.pickButton.enabled = YES;
                [self.spinner stopAnimating];
                self.statusLabel.text = ok
                    ? [NSString stringWithFormat:@"安装成功: %@（已上桌面）", url.lastPathComponent]
                    : [NSString stringWithFormat:@"安装失败: %@", error.localizedDescription ?: @"见下方日志"];
            });
        }
    });
}

@end

@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@property (nonatomic, strong) IPAInstallerViewController *rootVC;
@end

@implementation SceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)connectionOptions {
    (void)session;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.rootVC = [[IPAInstallerViewController alloc] init];
    self.window.rootViewController = self.rootVC;
    [self.window makeKeyAndVisible];
    UIOpenURLContext *ctx = connectionOptions.URLContexts.anyObject;
    if (ctx.URL.isFileURL) {
        [self.rootVC installIPAAtURL:ctx.URL securityScoped:YES];
    }
}

- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)URLContexts {
    (void)scene;
    UIOpenURLContext *ctx = URLContexts.anyObject;
    if (ctx.URL.isFileURL) {
        [self.rootVC installIPAAtURL:ctx.URL securityScoped:YES];
    }
}

@end

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation AppDelegate

- (UISceneConfiguration *)application:(UIApplication *)application configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession options:(UISceneConnectionOptions *)options {
    (void)application; (void)options;
    UISceneConfiguration *cfg = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:connectingSceneSession.role];
    cfg.delegateClass = [SceneDelegate class];
    return cfg;
}

@end

int main(int argc, char *argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([AppDelegate class]));
    }
}
