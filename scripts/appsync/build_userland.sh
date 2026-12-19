#!/bin/zsh
export PATH="$HOME/bin:$PATH"
set -e
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
FLAGS=(-target arm64-apple-ios16.5 -isysroot "$SDK" -fobjc-arc -O2 -Wall -Wextra -Werror)
mkdir -p ~/enuma-appsync/out/lib ~/enuma-appsync/out/wifi-bin ~/enuma-appsync/out/apps/IPAInstaller.app

# 1. UniXNUAppSync.dylib
xcrun clang $FLAGS -framework Foundation -dynamiclib \
  ~/enuma-appsync/AppSync.m ~/enuma-appsync/Signing.m \
  -install_name /usr/lib/UniXNUAppSync.dylib \
  -Wl,-reexport_framework,Foundation \
  -o ~/enuma-appsync/out/lib/UniXNUAppSync.dylib
codesign --force --sign - --pagesize 4096 --digest-algorithm sha256 --identifier org.unixnu.appsync ~/enuma-appsync/out/lib/UniXNUAppSync.dylib
codesign --verify --strict ~/enuma-appsync/out/lib/UniXNUAppSync.dylib

# 2. unixnu-appinst
xcrun clang $FLAGS -framework Foundation ~/enuma-appsync/appinst.m -o ~/enuma-appsync/out/wifi-bin/unixnu-appinst
python3 - <<'PY'
import plistlib
from pathlib import Path
Path("/Users/wh1stl3/enuma-appsync/appinst-entitlements.plist").write_bytes(plistlib.dumps({
    "application-identifier": "org.unixnu.appinst",
    "platform-application": True,
    "com.apple.private.mobileinstall.allowedSPI": ["Install", "InstallForLaunchServices"],
    "com.apple.security.exception.mach-lookup.global-name": ["com.apple.mobile.installd"],
}))
PY
codesign --force --sign - --pagesize 4096 --digest-algorithm sha256 --identifier org.unixnu.appinst --entitlements ~/enuma-appsync/appinst-entitlements.plist ~/enuma-appsync/out/wifi-bin/unixnu-appinst
codesign --verify --strict ~/enuma-appsync/out/wifi-bin/unixnu-appinst

# 3. IPAInstaller.app
xcrun clang $FLAGS -framework UIKit -framework Foundation -framework UniformTypeIdentifiers -lz \
  ~/enuma-appsync/IPAInstaller/main.m -o ~/enuma-appsync/out/apps/IPAInstaller.app/IPAInstaller
cp ~/enuma-appsync/IPAInstaller/Info.plist ~/enuma-appsync/out/apps/IPAInstaller.app/Info.plist
printf "APPL????" > ~/enuma-appsync/out/apps/IPAInstaller.app/PkgInfo
codesign --force --sign - --pagesize 4096 --digest-algorithm sha256 --identifier org.unixnu.enuma.ipainstaller --entitlements ~/enuma-appsync/IPAInstaller/entitlements.plist ~/enuma-appsync/out/apps/IPAInstaller.app
codesign --verify --strict ~/enuma-appsync/out/apps/IPAInstaller.app
rm -rf ~/enuma-appsync/ipa-stage && mkdir -p ~/enuma-appsync/ipa-stage/Payload
cp -R ~/enuma-appsync/out/apps/IPAInstaller.app ~/enuma-appsync/ipa-stage/Payload/
(cd ~/enuma-appsync/ipa-stage && zip -qry ~/enuma-appsync/out/apps/IPAInstaller.ipa Payload)

# 4. EnumaAppSyncTest.ipa (intentionally 16KiB ad-hoc / NOT 4KiB pre-resigned)
mkdir -p ~/enuma-appsync/test-app/Payload/EnumaAppSyncTest.app
cat > ~/enuma-appsync/test-app/main.m <<'M'
#import <UIKit/UIKit.h>
@interface TestVC : UIViewController @end
@implementation TestVC
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor systemGreenColor];
    UILabel *l = [[UILabel alloc] initWithFrame:CGRectMake(40, 120, 600, 120)];
    l.text = @"Enuma AppSync Sideload OK!";
    l.font = [UIFont boldSystemFontOfSize:32];
    l.textColor = [UIColor whiteColor];
    l.numberOfLines = 0;
    [self.view addSubview:l];
}
@end
@interface TestDel : UIResponder <UIApplicationDelegate>
@property (nonatomic, strong) UIWindow *window;
@end
@implementation TestDel
- (BOOL)application:(UIApplication *)a didFinishLaunchingWithOptions:(NSDictionary *)o {
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController = [[TestVC alloc] init];
    [self.window makeKeyAndVisible];
    return YES;
}
@end
int main(int c, char *v[]) { @autoreleasepool { return UIApplicationMain(c, v, nil, NSStringFromClass([TestDel class])); } }
M
xcrun clang $FLAGS -framework UIKit -framework Foundation ~/enuma-appsync/test-app/main.m -o ~/enuma-appsync/test-app/Payload/EnumaAppSyncTest.app/EnumaAppSyncTest
python3 - <<'PY'
import plistlib
from pathlib import Path
Path("/Users/wh1stl3/enuma-appsync/test-app/Payload/EnumaAppSyncTest.app/Info.plist").write_bytes(plistlib.dumps({
    "CFBundleIdentifier": "org.unixnu.enuma.appsynctest",
    "CFBundleName": "EnumaAppSyncTest",
    "CFBundleDisplayName": "AppSyncTest",
    "CFBundleExecutable": "EnumaAppSyncTest",
    "CFBundlePackageType": "APPL",
    "CFBundleShortVersionString": "1.0",
    "CFBundleVersion": "1",
    "LSRequiresIPhoneOS": True,
    "UILaunchScreen": {},
    "UIDeviceFamily": [1, 2],
}))
PY
printf "APPL????" > ~/enuma-appsync/test-app/Payload/EnumaAppSyncTest.app/PkgInfo
python3 - <<'PY'
import plistlib
from pathlib import Path
Path("/Users/wh1stl3/enuma-appsync/test-entitlements.plist").write_bytes(plistlib.dumps({
    "application-identifier": "org.unixnu.enuma.appsynctest",
}))
PY
codesign --force --sign - --pagesize 16384 --entitlements ~/enuma-appsync/test-entitlements.plist ~/enuma-appsync/test-app/Payload/EnumaAppSyncTest.app
cd ~/enuma-appsync/test-app && zip -qry ~/enuma-appsync/EnumaAppSyncTest.ipa Payload
echo "ALL_BUILT_OK"
