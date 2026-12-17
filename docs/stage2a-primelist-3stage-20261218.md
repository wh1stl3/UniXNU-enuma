# Stage 2a Verification Record: 21H461 Shader Primelist, AppsSmmuLock & 3-Stage Power-Up (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Verified Image**: `out/current/bootimg-0.bin` SHA-256 `d25cde22a781fc3308355d9141c8d36cb37e3e63a7977e2af038ce5f89602780`
- **Verification Status**: `self-checked` (on-device COM4 full-stack telemetry + 10× swipe FPS).

## 1. Changes Implemented

1. **iPadOS 17.7.11 (`21H461`) Shader Primelist (`ipados17-21H461.primelist`)**:
   - Extracted 164 `.metallib` paths (`system_library=150, applications=5, cryptex_os=2, other=7`) directly from `out/userdata-root/shngroot/root-components.img` + `044-76034-038.dmg` using `Denis0x00-UniXNU-j716f/scripts/extract-j716f-primelist.py` (`bb3e147`, BSD-2-Clause-Patent) and passed `--validate`.
   - Packed `addons/NativeAdrenoMetal.primelist` into `.cache/firmware/adreno/gpuaddon.bin` (19 files, SHA-256 `c59f3e91…`) via official `addon-add-dir.py` while preserving Turnip, `AdrenoMetal`, `EnumaAudio.driver`, and `adsp.mbn`.
2. **`AppsSmmuLock` & 3-Stage Event-Driven Peripheral Power-Up**:
   - Added `package/AppsSmmuLock.h` (ref: `pubglite55-UniXNU-nuwa/package/AppsSmmuLock.h` @ `2b6a816`, BSD-2-Clause-Patent) + `enuma_apps_smmu_lock()` / `enuma_apps_smmu_unlock()` / `enuma_wait_lockscreen_flips()` in `package/display/EnumaDpuSmmu.cpp`.
   - **Stage 1 (Pre-Lockscreen)**: `EnumaAudioDriver` (4 s register + 15 s ADSP bringup under `AppsSmmuLock`, down from 35 s).
   - **Stage 2 (Early Async)**: `EnumaWifiDriver` (10 s yield past GPU RSC DRV2, serialized under `AppsSmmuLock`, released before steady-state loop).
   - **Stage 3 (Post-Lockscreen `flips >= 15`)**: `EnumaBasebandDriver` & `EnumaCameraDriver` wait for `native_legacy_swapstat[9] >= 15` (180 s fallback) under `AppsSmmuLock`.
3. **Architecture & Cleanup Evaluations**:
   - `pdx203` `zzzzzzzzzq-no-dext-launch.patch`: Already covered by `dk=0` in `profiles/enuma/package.py` `KERNEL_ARGS`.
   - `gts7xlwifi` `t970-three-clusters.patch`: Changes `MAX_CPU_CLUSTERS` from `2` -> `3` in `board_config.h` (requires full `headers` + 800 `xnu-objects` ABI rebuild); deferred to keep incremental `xnu-objects` cache intact since `EnumaCpuFreq` already drives all 3 SM8250 EPSS clusters independently.
   - Added `/profiles/enuma/tree/` to `.gitignore` (contains >50 files; left on disk for manual user cleanup per `docs/context-brief.md` bulk-delete rule).
   - Defaulted `enuma-dsi-sleep=0` in `EnumaDpuSmmu.cpp` after hardware telemetry showed `DCS 0x11` resets the dual-DSI video-mode LCD from 120 Hz (`8.33 ms`) to 60 Hz (`16.66 ms`) on wake; DPU VBlank disarm + `native_legacy_panel_off=1` (PSCI idle) remain unconditionally active.

## 2. Hardware Verification Evidence (`d0fd0840`)

- **Lockscreen & Primelist**: Reached lockscreen (`flips=16`, `P50 8.33 ms`, `coh=0xf`) after first-boot 164-library shader pre-warm (`312.4 s`).
- **3-Stage Power-Up**:
  - Audio ready pre-lockscreen: `amps=8/8 lpass=5 apr_tx=897 AUDIO_UC open=1 sio=1 stop=1 clk=1 amps_pwr=0 io_act=0`.
  - Wi-Fi ready pre-lockscreen: `mst=2 rdy=1 BAR0[28]=0x1414c200 ce3_hp=5 ce3_tp=5 WIFI_BSS cnt=8`.
  - Baseband deferred cleanly post-lockscreen: `BB st=7 vid=0x030617cb`.
- **Full-Stack Zero Regression**: `CPU=300/710/844 L3=300 | GPU lvl=1 ok=58 err=0 rc=0`, `UFS hci=0x300 fua=3638 sense=0x0`, `BATT icl=1500 rb=1500`, `BACK_IN_FASTBOOT=true`.
