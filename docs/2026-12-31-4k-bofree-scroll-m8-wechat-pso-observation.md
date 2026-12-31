# 4K Optimization Observation: `BoFree` Async Batch Reclaim, Scroll Tuning, `M8` Idle-Warn & `M9` Touch Guard (2026-12-31)

- **Target**: Xiaomi Pad 5 Pro 5G (`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB pages, serial `<enuma-serial>`)
- **Branch / Base**: `UniXNU-enuma` `main` (based on `ba672cd`, no feature branch, no push)
- **Defaults Preserved**: `enuma-baseband=0`, `M1=NO`, `ls_opt=1`
- **Image Size**: `182,534,144 B` (`174.08 MiB`, limit `184,549,376 B` / `176 MiB`, headroom `2,015,232 B`)

## 1. Summary of Changes

### Stage 1 — `#71` `payload-base` Input Declaration & `#59` Active Scroll Tuning
- Declared `.cache/firmware/adreno/gpuaddon-nativemetal.bin` (`kind: "external"`, pinned SHA-256) in `nodes.payload-base.inputs` of `profiles/enuma/profile.json` and added a regression assertion in `scripts/tests/test_enuma_phase2_incremental.py`.
- Tuned `package/power/EnumaFreqOptPolicy.h` (while keeping `ENUMA_GPU_DCVS_DEEP_IDLE_MS_DEFAULT = 500u` and `ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT = 900u` so `#74` idle OPP 0 is preserved):
  - `ENUMA_GPU_DCVS_BOOST_MS_DEFAULT`: `300u -> 550u`
  - `ENUMA_GPU_DCVS_UP_SPAN_DEFAULT`: `3u -> 2u`
  - `ENUMA_GPU_DCVS_TOP_BUSY_PM`: `450u -> 350u`
  - `ENUMA_CPU_TOUCH_BURST_MS_DEFAULT`: `250u -> 450u`
  - `ENUMA_CPU_TOUCH_BOOST_MS_DEFAULT`: `600u -> 750u`
  - Added `touch_boost` and `frame_floor` unpark guards to `enuma_prime_park_update()` (callsite updated in `package/power/EnumaCpuFreq.cpp`, unit tests updated in `package/power/test_freq_opt.c`).

### Stage 2 — `#59` `BoFree` Async Batch Reclaim Queue
- Added pure C11 bounded ring-buffer state machine `package/gpu/EnumaGpuBoReclaimCore.h` (`CAP=128`, `MAX_BYTES=32 MiB`, `BATCH=16`, explicit `pressure`/`full`/`bytes_cap` sync fallbacks).
- Added multi-threaded Host C11 ASan+UBSan stress test `package/gpu/test_gpu_bo_reclaim.c` (4 producers + 1 consumer, verifying every BO is freed exactly once with zero UAF/double-free/loss), wired into `scripts/run_host_c_tests.sh` and `.github/workflows/ci.yml`.
- Integrated `enuma_bo_reclaim_submit()` into `profiles/enuma/binding_gpu.py` (`NativeAdrenoPublish.cpp`):
  - `gBoReclaimLock` is never nested with `g.lock`.
  - `NativeAdrenoMemory::discardSystem()` always runs outside `gBoReclaimLock`.
  - `enuma_gpu_jetsam_reclaim()` remains 100% lock-free.
  - Lazy worker startup uses CAS `0 -> 1 -> 2` without holding a spinlock across sleepable allocations.
- Added weak-imported `enuma_gpu_bo_reclaim_get_diag` telemetry (`BO_RECLAIM`) to `COM4 gpu` in `package/usb/EnumaUsbCdc.cpp`.

### Stage 3 — `#72 D2` Audit & `#72 M8` (`memorystatus-idle-warn`)
- `#72 D2`: `mac-mini` SSH timed out (`ConnectTimeout=5`) from WSL; previously verified present in `ba672cd`.
- `#72 M8`: Verified `tg-iso-objects.py` and `bind-vfsops-object.py` are already active. Ported `arm64-memorystatus-idle-warn` cleanly to `xnu-b7545ced` (`10063.141.1`):
  - Added `patches/xnu/enuma-memorystatus-idle-warn.patch` (`P_MEMSTAT_INACTIVE_WARNED`, `memorystatus_warn_process_ref`, `NOTE_MEMORYSTATUS_PRESSURE_WARN`), registered in `patches/xnu/series` and `profiles/enuma/profile.json` (`headers`, `xnu-compile-flags`, `sdk-headers`, `xnu-objects`).
  - Added the `bsd/kern/kern_memorystatus.c` idle-warn hunks directly in `profiles/enuma/kern-memorystatus-object.py` (no ghost patch).

### Stage 4 — `#72 M9` Low-Risk Peripheral Alignment
- Added `package/touch/EnumaTouchGuard.h` (pure C11 stuck-contact detector: 8 s stationary near screen edge, 20 s anywhere) and Host C ASan+UBSan test `package/touch/test_touch_guard.c`; wired into `package/touch/EnumaTouchDriver.cpp`, `profiles/enuma/binding_hid.py`, `scripts/run_host_c_tests.sh`, and `.github/workflows/ci.yml`.
- Audited `package/wifi/WifiScanPolicy.h`: already enforces `SHENG_WIFI_LINK_SETTLE_MS=15000u` and `SHENG_WIFI_RESCAN_MS=60000u` (verified live `scan_throttled=38 scan_air=1`). Kept `Sm8250Pcie.c` ASPM disabled to prevent QCA6390 link drops.
- Kept `package/audio/EnumaAudioGuard.h` unchanged (`AUDIO st=5 amps=8/8`).

## 2. WSL 7-Gate Verification (`run-build.sh --verify`)
- `[1/7]` `EXT4 BIND MOUNTS`: `.bk-cache -> ext4`, `.bk-work -> ext4` — PASS
- `[2/7]` `BK CHECK INPUTS`: `531 unique files, 0 failures, 0 historical dependencies` — PASS
- `[3/7]` `BUILD (buildkit)`: incremental `BUILD_ELAPSED_SEC=30` (5/69 nodes executed: `gpu-binding`, `board-drivers`, `final-native`, `final-prelink`, `bootimg`) — PASS
- `[4/7]` `BOOTIMG SIZE <= 176 MiB`: `182,534,144 B (174 MiB)`, headroom `2,015,232 B` — PASS
- `[5/7]` `DEFAULT enuma-baseband=0`: OK — PASS
- `[6/7]` `PORTING RECORD`: `14 structured areas checked` — PASS
- `[7/7]` `HOST C + PYTHON`: Host C `PASS=35 FAIL=0` (ASan+UBSan), Python `Ran 106 tests in 1.814s — OK (skipped=2)` — PASS

## 3. Live `enuma` (`COM4`) Verification
- **Boot & Peripherals**:
  - `fastboot -s <enuma-serial> getvar product` -> `enuma`, `fastboot boot` succeeded (`5.055s`).
  - `PROF_CS4K`: `cache_hits=28 cache_misses=0` (`9.93 MB`).
  - `AUDIO`: `st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0`.
  - `WIFI`: `st=3 err=0 en0=1 rssi=-34 rate=1200.9`, `scan_throttled=38 scan_air=1`.
  - `GPU`: `st=10 pub=1 ok=86 err=0 rc=0 GPU_REC n=0`.
  - `BATT_FG`: `m_soc=100%`, `m_t=28-30°C`, post-test steady `m_ma=0 mA` (zero net discharge).
- **`BO_RECLAIM` & Memory Telemetry (Post-Douyin & WeChat)**:
  - Post-boot Home: `BO_RECLAIM enq=12 drn=12 sync=0 cur=0 maxd=4 maxkib=2048`.
  - Post-Douyin 8-swipe: `BO_RECLAIM enq=91 drn=91 sync=0 cur=0 maxd=10 maxkib=29372`, `BO_MEM live=21M peak=103M`, `IMP_MEM live=0(0K) peak=147864K tot=124`.
  - Post-WeChat #1: `BO_RECLAIM enq=109 drn=109 sync=0 cur=0 maxd=10 maxkib=29372`, `BO_MEM live=23M peak=103M`, `IMP_MEM live=0(0K) peak=147864K tot=142`.
  - Cumulative `GPU_METH_US free`: delta between `t=263s` (`free4=215, 494457us`) and `t=337s` (`free4=251, 563488us`) was `36` calls / `69,031 us` (`1,917 us/call`, which includes `18` `IMP_MEM` frees plus `18` async `BO_RECLAIM` frees).
- **Frametime (`FRAMETIME_P`)**:
  - Bilibili launch/scroll window (`flips=347`): `avg=95.0fps (10.51ms)`, `p50=8.39ms`, `p95=24.54ms`, `p99=43.10ms`, `jank33=8` (vs prior `#74` `84.9fps / >33.3ms=7`).
  - Douyin active window (`flips=495`): `avg=100.7fps (9.92ms)`, `p50=8.48ms`, `p95=14.04ms`, `p99=20.59ms`, `jank33=1`.
  - WeChat Cold Start #1 window (`flips=615`): `avg=95.9fps (10.41ms)`, `p50=9.95ms`, `p95=13.90ms`, `p99=16.65ms`, `jank33=1`.
- **Open Notes**:
  - WeChat `nmv2-stats` was not present in the 16 KiB `klog` ring buffer during the probe (ring filled by `IOMemoryDescriptor physical with managed page` messages); dedicated userland `os_log`/`log stream` capture is still needed for exact Cold Start #2 `pso`/`air` percentages.
  - `PROF_IDLE` during the early `114-302s` window still showed background boot indexing (`u=1000/419/102`, `PROF_DDR active=0`, `GPU lvl=1`).
