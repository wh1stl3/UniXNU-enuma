#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-clang}"
if ! command -v "$CC" >/dev/null 2>&1; then
  CC="gcc"
fi

TMPDIR_TESTS="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_TESTS"' EXIT

CFLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined)
PASS=0
FAIL=0

RUNNER=()
if command -v setarch >/dev/null 2>&1 && setarch "$(uname -m)" -R true >/dev/null 2>&1; then
  RUNNER=(setarch "$(uname -m)" -R)
fi

run_test() {
  local name="$1"
  shift
  local bin="$TMPDIR_TESTS/$name"
  echo "[TEST] $name"
  if "$CC" "${CFLAGS[@]}" "$@" -o "$bin" && "${RUNNER[@]}" "$bin"; then
    PASS=$((PASS + 1))
  else
    echo "[FAIL] $name" >&2
    FAIL=$((FAIL + 1))
  fi
}

run_test test_boot_timing package/test_boot_timing.c -Ipackage
run_test test_audio package/audio/test_audio.c package/audio/BoleroTxMacro.c package/audio/Cs35l41Amp.c package/audio/Sm8250LpassAudio.c -Ipackage/audio -lm
run_test test_baseband package/baseband/test_baseband.c package/baseband/Sm8250Pcie2Modem.c package/baseband/Sdx55Mhi.c package/baseband/Sdx55Rmtfs.c -Ipackage/baseband
run_test test_gnss_loc package/baseband/test_gnss_loc.c package/baseband/Sdx55QmiLoc.c package/baseband/Sdx55QmiWms.c -Ipackage/baseband
run_test test_bt package/bluetooth/test_bt.c -Ipackage/bluetooth
run_test test_camera package/camera/test_camera.c package/camera/EnumaCameraSensor.c package/camera/Pm8008Regulator.c package/camera/Sm8250Camss.c -Ipackage/camera
run_test test_ubwc_slots package/display/test_ubwc_slots.c -Ipackage/display
run_test test_dfps package/display/test_dfps.c -Ipackage/display
run_test test_wechat_tramp4k package/compat/test_wechat_tramp4k.c -Ipackage/compat
run_test test_cs4k_cache package/compat/test_cs4k_cache.c -Ipackage/compat
run_test test_fairplay_aes package/fairplay/test_fairplay_aes.c -Ipackage/fairplay
run_test test_a650_hw_init package/gpu/test_a650_hw_init.c package/gpu/EnumaA650HwInit.c -Ipackage/gpu
run_test test_a650_zap package/gpu/test_a650_zap.c package/gpu/EnumaA650Zap.c -Ipackage/gpu
run_test test_gpu_purge package/gpu/test_gpu_purge.c -Ipackage/gpu -pthread
run_test test_gpu_bo_reclaim package/gpu/test_gpu_bo_reclaim.c -Ipackage/gpu -pthread
run_test test_gpu_hurry package/gpu/test_gpu_hurry.c -Ipackage/gpu
run_test test_fastchg package/power/test_fastchg.c package/power/Bq25970Pump.c package/power/Pm8150bPdPhy.c -Ipackage/power
run_test test_geni_i2c package/power/test_geni_i2c.c package/power/EnumaGeniI2c.c -Ipackage/power
run_test test_passcode_aks package/keystore/test_passcode_aks.c package/keystore/EnumaPasscodeCore.c -Ipackage/keystore
run_test test_faceid_core package/keystore/test_faceid_core.c -Ipackage/keystore
run_test test_rtc package/power/test_rtc.c package/power/EnumaRtcCore.c -Ipackage/power
run_test test_thermal package/power/test_thermal.c package/power/EnumaThermalCore.c -Ipackage/power
run_test test_sched_policy package/power/test_sched_policy.c -Ipackage/power
run_test test_freq_opt package/power/test_freq_opt.c -Ipackage/power
run_test test_timebase_compat package/power/test_timebase_compat.c -Ipackage/power
run_test test_sensors package/sensors/test_sensors.c -Ipackage/sensors
run_test test_ufs_queue package/storage/test_ufs_queue.c -Ipackage/storage
run_test test_buttons package/touch/test_buttons.c -Ipackage/touch
run_test test_touch_guard package/touch/test_touch_guard.c -Ipackage/touch
run_test test_nvt36523 package/touch/test_nvt36523.c package/touch/Nvt36523.c -Ipackage/touch
run_test test_autotest package/usb/test_autotest.c package/usb/EnumaFrameTrace.c package/usb/EnumaAutotestCore.c -Ipackage/usb
run_test test_ubwc_decode package/usb/test_ubwc_decode.c -Ipackage/usb
run_test test_lasthang package/usb/test_lasthang.c -Ipackage/usb
run_test test_dwc3 package/usb/tests/test_dwc3.c package/usb/Sm8250Dwc3.c -Ipackage/usb
run_test test_venus package/video/test_venus.c package/video/EnumaVenusCore.c -Ipackage/video
run_test test_venus_lifecycle package/video/test_venus_lifecycle.c -Ipackage/video
run_test test_vt_direct package/video/test_vt_direct.c -Ipackage/video
run_test test_wifi package/wifi/test_wifi.c package/wifi/Sm8250Pcie.c package/wifi/Qca6390Wifi.c -Ipackage/wifi
run_test test_wifi_tlv package/wifi/test_wifi_tlv.c -Ipackage/wifi

echo "Host C tests summary: PASS=$PASS FAIL=$FAIL"
if [ "$FAIL" -ne 0 ]; then
  exit 1
fi
