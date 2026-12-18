# Stage 1 Verification Record: Deep Power Closeout & 120 Hz HS-Mode Wake (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Verified Image**: `out/current/bootimg-0.bin` SHA-256 `39cea1761e82aadfdfcae3e8c9536803d7c11822065e107597fc24787c6f6179` (verified via temporary `fastboot boot`, then flashed to `boot_a`)
- **Verification Status**: `self-checked` (unattended COM4 full-stack telemetry, 15 s `standby 1` soak, HS-mode `0x28`/`0x29` 120 Hz wake gate, and A/B 10× swipe benchmark).

## 1. Changes Implemented

1. **Post-Lockscreen Adaptive Bright-Screen PSCI (`mode=2`) & Baseband/Banner Closeout**:
   - `profiles/enuma/package.py`: set `enuma-baseband=0` (eliminating SDX55M PCIe2 idle power when cellular is unused; `enuma-baseband=1` / `enuma-bb=1` restores modem on demand) and `enuma-live-banner=0` (removing continuous framebuffer banner redraws while keeping `boot-progress=2` and `COM4`).
   - `package/baseband/EnumaBasebandDriver.cpp`: accepts both `enuma-baseband` and `enuma-bb` boot-args (default `0`).
   - `package/power/EnumaPowerControl.cpp`: keeps `armcpu-psci-idle=1` during early boot (preventing 4,300+ early-boot PSCI power-downs that delayed lockscreen) and automatically promotes `armcpu-psci-idle` `1 -> 2` once lockscreen is reached (`flips >= 4`), preserving `armcpu-psci-idle=0` and `enuma-psci-auto=0` overrides.
2. **120 Hz Wake Restore — Unlocking `enuma-dsi-sleep=1`**:
   - Root cause: `enuma` uses a dual-DSI C-PHY **video-mode** LCD (`dsi0_ctrl=0x77 dsi1_ctrl=0x77`). Clearing `VIDEO_MODE_EN` and issuing LP-mode `DCS 0x10`/`0x11` locked the video engine (`dsi_rc=1/2`, black screen with backlight on, or 60 Hz reset).
   - Fix (`package/display/EnumaDpuSmmu.cpp`): aligned with `sm8250-xiaomi-enuma.dts` (`qcom,mdss-dsi-displayoff-command-state = "dsi_hs_mode"` / `displayon-command-state = "dsi_hs_mode"`). Keeps `VIDEO_MODE_EN` (`0x77`) intact and issues **HS-mode** (`USE_LPM=0`) `DCS 0x28` (DISPLAY_OFF) on standby and `DCS 0x29` (DISPLAY_ON) on wake on both DSI0 & DSI1; defaulted `enuma-dsi-sleep=1` (with `enuma-dsi-sleep=0` fallback).
3. **Wi-Fi WPA3-SAE / 802.11w MFP + 802.11 Power Save (`kPowerSave`)**:
   - `package/wifi/WifiScan.h`: added `SHENG_WIFI_CAP_TKIP (1)`, `SHENG_WIFI_CAP_WPA1 (13)`, `SHENG_WIFI_CAP_MFP_CAPABLE (48)`, `SHENG_WIFI_CAP_MFP_REQUIRED (49)`, `SHENG_WIFI_CAP_SAE (75)`, `SHENG_WIFI_CAP_SAE_SHA256 (76)` (ref: `UniXNU-sheng/package/WifiScan.h`, BSD-2-Clause-Patent) alongside `unixnu-wpa_supplicant` `CONFIG_SAE=y` + `SET sae_pwe 2`.
   - `package/wifi/EnumaAth11kNet.cpp`: wired `Apple80211` `kPowerSave` SET/GET (`gPowerSaveMode`, default `1`, keeping QCA6390 PCIe ASPM/L1SS strictly disabled).
4. **A650 GPU IFPC Plumbing (`enuma-gpu-ifpc`)**:
   - `package/gpu/EnumaGpuStage1.cpp`: wired `NativeAdrenoRingIo::fence_status` (`GMU_AHB_FENCE_STATUS 0x5010` / `CLR 0x5011`) and `enuma-gpu-ifpc` boot-arg (`0x50c2=0x4000`, `0x50c0=0x9c40401`). Kept default `enuma-gpu-ifpc=0` because `NativeAdrenoCpInitConfig::pwrup_reglist_iova = 0` (no A650 GX restore register list yet; safe zero-regression default).

## 2. Hardware Verification Evidence (`d0fd0840`)

| Check | Result |
| --- | --- |
| Boot & RAM | `COM4_OPEN elapsed=36.9s`, `LOCKSCREEN_READY flips=5`, `MEM max_mem=7166 MiB sane_size=6994 MiB` |
| HS-Mode `standby 1` (15 s soak) | `STANDBY set=1 act=1 dsi_rc=0`, `dsi0_ver=0x20040000 dsi0_ctrl=0x77 dsi1_ctrl=0x77 en=1` |
| `PSCI mode=2` (auto-promoted) | `cur_mode=2`, 15 s standby `att=0->20 pd=0->19 err=0`; post-swipe `att=2181 pd=2177 err=0` |
| HS-Mode `standby 0` (120 Hz wake) | `STANDBY set=0 act=0 dsi_rc=0`, post-wake animation **`avg=121.7 FPS (8.21 ms) / P50=8.32 ms / P95=8.43 ms / jank16/33=0/0`** |
| Post-Wake 10× Swipe A/B | `PSCI mode=2`: `avg=85.0 FPS / P50=10.48 ms / low1=23.1 FPS / GPU_REC n=0`; `PSCI mode=1`: `avg=84.1 FPS / P50=11.02 ms / low1=19.0 FPS` (zero regression from `mode=2`) |
| Baseband / Wi-Fi / Audio / UFS | `BB st=0`, `WIFI_SCAN_NOW bss=12` (`en0=1 ctl=sess:1/conn:1 dma fail=0`), `AUDIO amps=8/8 amps_pwr=0 io_act=0`, `UFS hci=0x300 fua=2867 sense=0x0`, `T=30/28/23 °C` |
