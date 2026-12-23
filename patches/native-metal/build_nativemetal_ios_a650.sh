#!/bin/bash
set -euo pipefail
export PATH="$HOME/.cargo/bin:/usr/local/bin:/usr/bin:/bin"

ROOT="$HOME/enuma-nativemetal-21h461/src"
MESA_SRC="$HOME/enuma-gpu-p1/.cache/mesa-work"
MESA_IOS="$HOME/enuma-gpu-p1/build/mesa-tu-ios"
SDK="$HOME/sdks/iPhoneOS16.5.sdk"
OUT="$HOME/enuma-nativemetal-21h461/ios-a650-out"
mkdir -p "$OUT/pm4" "$OUT/air" "$OUT/bundle/NativeAdrenoMetal.bundle"

# Apply FoXLinne iOS fixes (f3cfc3e + 05b23e9) idempotently to NativeAdrenoMetalV2.mm
python3 - "$ROOT/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
t = p.read_text()
old1 = '    NSData *data = [NSData dataWithContentsOfURL:url options:NSDataReadingMappedIfSafe error:error];'
if 'url.scheme && !url.host' not in t and old1 in t:
    t = t.replace(old1,
        '    if (!url.scheme && !url.host && !url.baseURL && [url.path hasPrefix:@"/"]) {\n'
        '        url = [NSURL fileURLWithPath:url.path isDirectory:NO];\n'
        '    }\n' + old1, 1)
old2 = 'else if ((scope & MTLBarrierScopeRenderTargets) == 0 &&'
if old2 in t:
    t = t.replace(old2, 'else if (((NSUInteger)scope & kNMV2BarrierScopeRenderTargets) == 0 &&', 1)
p.write_text(t)
print("Patched NativeAdrenoMetalV2.mm for iOS SDK cleanly")
PY

echo "=== 1. Cargo test (schema + backend-xnu-adreno) ==="
cd "$ROOT"
cargo test -p native-metal-schema --lib
cargo test -p backend-xnu-adreno --lib -- --test-threads=4

echo "=== 2. Cargo build native-metal-v2-ffi for aarch64-apple-ios ==="
SDKROOT="$SDK" IPHONEOS_DEPLOYMENT_TARGET=17.0 \
  cargo build -p native-metal-v2-ffi --release --target aarch64-apple-ios
FFI_LIB="$ROOT/target/aarch64-apple-ios/release/libnative_metal_v2_ffi.a"
ls -lh "$FFI_LIB"

IOS_CFLAGS=(
  clang++ -target arm64-apple-ios17.0 -isysroot "$SDK"
  -std=c++20 -O3 -flto=thin -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-declarations
  -DNDEBUG
)

echo "=== 3. Cross-compile cpp/pm4-a650 for arm64-apple-ios17.0 ==="
PM4_OBJS=()
for f in descriptors_a740.cpp ubwc_a740.cpp ib_writer.cpp emitter.cpp sysmem_3d.cpp gmem_a740.cpp; do
  o="$OUT/pm4/${f}.o"
  PM4_OBJS+=("$o")
  "${IOS_CFLAGS[@]}" \
    -I "$ROOT/cpp/pm4-a650/include" \
    -I "$ROOT/cpp/pm4-a740/third_party/mesa-registers/generated" \
    -I "$ROOT/schema/include" \
    -c "$ROOT/cpp/pm4-a650/src/$f" -o "$o" &
done
wait
ar rcs "$OUT/libpm4_a650.a" "${PM4_OBJS[@]}"
ls -lh "$OUT/libpm4_a650.a"

echo "=== 4. Cross-compile cpp/air-to-nir for arm64-apple-ios17.0 ==="
AIR_OBJS=()
for f in mtlb_parser.cpp bitcode_reader.cpp air_metadata.cpp air_to_nir.cpp ir3_pipeline.cpp air_to_nir_cabi.cpp air_cache.cpp; do
  o="$OUT/air/${f}.o"
  AIR_OBJS+=("$o")
  "${IOS_CFLAGS[@]}" \
    -DNM_AIR_HAS_MESA=1 \
    -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 \
    -DHAVE_PTHREAD=1 -DHAVE_TIMESPEC_GET=1 -DHAVE_STRUCT_TIMESPEC=1 \
    -I "$ROOT/cpp/air-to-nir/include" -I "$ROOT/cpp/air-to-nir/src" \
    -isystem "$MESA_SRC/include" -isystem "$MESA_SRC/src" \
    -isystem "$MESA_SRC/src/compiler" -isystem "$MESA_SRC/src/compiler/nir" \
    -isystem "$MESA_SRC/src/freedreno" -isystem "$MESA_SRC/src/freedreno/common" -isystem "$MESA_SRC/src/freedreno/ir3" \
    -isystem "$MESA_IOS/src" -isystem "$MESA_IOS/src/compiler" -isystem "$MESA_IOS/src/compiler/nir" \
    -isystem "$MESA_IOS/src/freedreno/ir3" -isystem "$MESA_IOS/src/freedreno/isa" \
    -c "$ROOT/cpp/air-to-nir/src/$f" -o "$o" &
done
wait
ar rcs "$OUT/libair_to_nir.a" "${AIR_OBJS[@]}"
ls -lh "$OUT/libair_to_nir.a"

echo "=== 5. Cross-compile & link NativeAdrenoMetalV2.mm -> NativeAdrenoMetal.bundle ==="
MESA_IOS_LIBS=(
  "$MESA_IOS/src/freedreno/ir3/libfreedreno_ir3.a"
  "$MESA_IOS/src/freedreno/isa/libir3encode.a"
  "$MESA_IOS/src/freedreno/isa/libir3decode.a"
  "$MESA_IOS/src/freedreno/common/libfreedreno_common.a"
  "$MESA_IOS/src/compiler/nir/libnir.a"
  "$MESA_IOS/src/compiler/isaspec/libisaspec.a"
  "$MESA_IOS/src/compiler/libcompiler.a"
  "$MESA_IOS/src/util/libmesa_util.a"
  "$MESA_IOS/src/c11/impl/libmesa_util_c11.a"
  "$MESA_IOS/src/util/libmesa_util_simd.a"
  "$MESA_IOS/src/util/blake3/libblake3.a"
)

BUNDLE="$OUT/bundle/NativeAdrenoMetal.bundle"
EXE="$BUNDLE/NativeAdrenoMetal"
"${IOS_CFLAGS[@]}" \
  -fobjc-arc -fno-objc-exceptions -bundle \
  -include "$HOME/enuma-nativemetal-21h461/ios165_metal_compat.h" \
  -DNATIVE_METAL_BUILD_ID='"enuma-nativemetal-a650"' \
  -I "$ROOT/objc/NativeAdrenoMetalV2" \
  -I "$ROOT/cpp/pm4-a650/include" \
  -I "$ROOT/cpp/pm4-a740/third_party/mesa-registers/generated" \
  -I "$ROOT/cpp/air-to-nir/include" \
  -I "$ROOT/schema/include" \
  -x objective-c++ "$ROOT/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm" \
  -x none \
  "$FFI_LIB" "$OUT/libpm4_a650.a" "$OUT/libair_to_nir.a" "${MESA_IOS_LIBS[@]}" \
  -Wl,-dead_strip -lobjc -lz -lc++ \
  -framework Foundation -framework Metal -framework IOSurface -framework CoreFoundation -framework IOKit \
  -o "$EXE"

strip -x "$EXE"
python3 - "$BUNDLE/Info.plist" <<'PY'
import plistlib, sys
from pathlib import Path
Path(sys.argv[1]).write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier="org.blu-sharky.NativeAdrenoMetal",
    CFBundleExecutable="NativeAdrenoMetal",
    CFBundlePackageType="BNDL",
    CFBundleVersion="1",
    CFBundleShortVersionString="1",
    NSPrincipalClass="NativeAdrenoMetalDevice",
    MinimumOSVersion="17.0",
), fmt=plistlib.FMT_XML))
PY

codesign --force --sign - --pagesize 4096 --identifier org.blu-sharky.NativeAdrenoMetal "$BUNDLE"
codesign --verify --strict "$BUNDLE"
codesign --display --verbose=4 "$BUNDLE" 2>&1 | grep -E '^(CDHash|Page size|Identifier)='
ls -lh "$EXE"
echo "IOS_A650_BUNDLE_BUILD_DONE"
