#!/bin/zsh
export PATH="$HOME/bin:$PATH"
set -e
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
FLAGS=(-target arm64-apple-ios16.5 -isysroot "$SDK" -fobjc-arc -O2 -Wall -Wextra -Werror)
mkdir -p ~/enuma-appsync/out/lib

# 1. UniXNUAppSync.dylib (shared: re-exported by libredwood_fp.dylib into installd)
xcrun clang $FLAGS -framework Foundation -dynamiclib \
  ~/enuma-appsync/AppSync.m ~/enuma-appsync/Signing.m \
  -install_name /usr/lib/UniXNUAppSync.dylib \
  -Wl,-reexport_framework,Foundation \
  -o ~/enuma-appsync/out/lib/UniXNUAppSync.dylib
codesign --force --sign - --pagesize 4096 --digest-algorithm sha256 --identifier org.unixnu.appsync ~/enuma-appsync/out/lib/UniXNUAppSync.dylib
codesign --verify --strict ~/enuma-appsync/out/lib/UniXNUAppSync.dylib
echo "SHARED_APPSYNC_BUILT_OK"
