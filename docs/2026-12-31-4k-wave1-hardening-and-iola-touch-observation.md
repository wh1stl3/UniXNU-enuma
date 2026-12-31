# 2026-12-31 Wave 1 Hardening (`#76`) + K90 Touch Boost Overhaul (`#75`) Observation

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma`, `<enuma-serial>`, SM8250-AC, iPadOS 17.7.11 `21H461`, arm64, 4 KiB page)
- **Branches**: `UniXNU-enuma` `main` & `UniXNU-sm8250-common` `main` (no feature branches, local commits only)
- **Boot image**: `out/current/bootimg-0.bin` = **`182,534,144 B` (`174 MiB <= 176 MiB`, headroom `2,015,232 B`)**, default `enuma-baseband=0`, `M1=NO`, `ls_opt=1`
- **Flashing**: `fastboot -s <enuma-serial> getvar product == enuma` → `fastboot boot` only (never touched `boot_a`)

## 1. Summary of Changes

### `#76` Wave A — HFI / Clocks / UFS / CPU Thermal Direct Drop
- `UniXNU-sm8250-common/kits/Sm8250Platform/A650Gmu.c`:
  - Fixed `hfi_recover_transient_timeout()` reading `q1[5]` (always `0`) → `q1[3]` (`== HFI_QUEUE_WORDS = 1024`) with 4-word alignment check on `q1_rd` / `q1_wr`.
  - Checked `core_write(GMU_GMU2HOST_INTR_CLR)` and `barrier()` return values on late-ACK success path; poisons HFI on failure instead of silently succeeding.
- `UniXNU-sm8250-common/kits/Sm8250Platform/A650GmuPower.c`:
  - Unified cleanup in `A650GpuRcgSet()` restoring/clearing forced `A650_RCG_ROOT_EN` on all error/timeout exits.
  - Added rollback of branches, wake/sleep bits, and `GPLL0` votes on partial failure in `A650GmuClocksEnable()`.
- `UniXNU-sm8250-common/kits/Sm8250Platform/A650GmuTests.c`:
  - Added tests for `A650GmuSetPerf` transient timeout recovery (`q1[3]==1024`), firmware error, misaligned Q1 refusal, and late-ACK `INTR_CLR` failure.
  - Compile-verified cleanly with `aarch64-linux-gnu-gcc -std=c11 -Wall -Wextra -Werror` (both `A650GmuTests` and `A650GmuPower.c`); `qemu-aarch64` is not installed on the x86_64 WSL host so runtime execution was skipped here.
- `UniXNU-enuma/profiles/enuma/store-ufs.py`:
  - Fixed lost wakeup on first async submission: re-checks `__atomic_load_n(&gAsyncSubmittedMask, __ATOMIC_ACQUIRE)` after `assert_wait`, cancels wait and switches to 200 ms `assert_wait_timeout` if already submitted.
- `UniXNU-enuma/package/power/EnumaCpuFreq.cpp` & `EnumaThermal.cpp`:
  - Bypassed `EPSS_RAMPDOWN_TICKS` damping via `enuma_cpufreq_ceiling_step()` whenever `dom.cur_idx > ceil_idx` (0-tick drop on thermal/BCL ceiling drop).
  - Wired weak `enuma_cpufreq_kick()` on thermal level escalation.

### `#76` Wave B — Venus DMA / TLBSYNC / ACK Lifecycle & Concurrency
- Created `package/video/EnumaVenusLifecycleCore.h` and `package/video/test_venus_lifecycle.c` (added to `scripts/run_host_c_tests.sh`, covered by CI).
- `package/video/EnumaVenus.{h,cpp}`:
  - `vsmmu_tlbi_sync_locked()` now returns `int` (`0` / `-110` / `-5`), marks `g_vsmmu.faulted = true`, and increments `enuma_venus_diag[5]` on timeout.
  - `enuma_venus_smmu_map_desc()` clears `vsmmu_bitmap_clear()` on mid-map `getPhysicalSegment()` failure and quarantines IOVA on TLBSYNC timeout.
  - `enuma_venus_smmu_unmap()` now returns `int`; leaves IOVA bitmap set (quarantined) on TLBSYNC timeout.
- `package/video/EnumaVenusMedia.cpp`:
  - Serialized `wait_sync_locked()` with `ctrl_wait` busy flag + monotonic generation counter so concurrent control calls cannot clobber `wait_type`/`wait_done`/`wait_err`.
  - Gated buffer release (`unmap_ext_slot`, `release_int_buf`, `release_dpb_slot`, close `eos_bmd`) on firmware ACK and `enuma_venus_smmu_unmap() == 0`; quarantines descriptors on timeout instead of freeing DMA-accessible pages.

### `#76` Wave C — TSENS Per-Domain Failsafe, SMMU TLBSYNC, DDR Serialization & P2
- `package/power/EnumaThermal.{h,cpp}`, `EnumaThermalCore.c`, `test_thermal.c`:
  - Added `enuma_tsens_domain_failsafe` / `enuma_thermal_apply_domain_failsafe()` tracking Silver, Gold/Prime, and GPU validity independently.
- `package/wifi/EnumaWifiDriver.cpp`:
  - Both `CB_TLBSYNC` loops check timeout and refuse to publish `g_arena.ready = true` or `g_ath11k_cb6_coherent = true` on timeout.
- `package/gpu/EnumaGpuStage1.cpp`:
  - `enuma_rpmh_vote_ddr()` holds `g_ddr_bw_lock`, uses explicit `ENUMA_DDR_TIER_MID` (not `true`), and publishes `g_ddr_mc0_addr`/`g_ddr_sh0_addr`/`g_ddr_acv_addr` only after initial vote succeeds.
- `package/touch/EnumaTouchGuard.h` & `test_touch_guard.c`:
  - Two-phase slot update (release lifted-off slots before allocating new IDs so 10-finger turnover never drops first frame).
- `package/bluetooth/EnumaBtBoard.h`, `EnumaBtDriver.cpp`, `test_bt.c`:
  - Added `enuma_bt_ibs_commit_sleep(s, txOk)`; commits `ENUMA_BT_IBS_ASLEEP` only when `uart6SendFifo()` succeeds.
- `package/gpu/EnumaGpuBoReclaimCore.h`, `profiles/enuma/binding_gpu.py`, `package/usb/EnumaUsbCdc.cpp`, `package/gpu/test_gpu_bo_reclaim.c`:
  - Added `inflight_bytes` + `max_total_bytes` + `enuma_bo_reclaim_finish()`; budget enforces `queued_bytes + inflight_bytes <= 32 MiB`. Exposed `inflightkib=` in `COM4 gpu` `BO_RECLAIM`.

### `#75` `iola1999` K90 Gentle Touch Boost + 4.17 ms Half-Frame Rush
- `package/touch/EnumaTouchDriver.cpp`: separated initial `DOWN` (`prev_count == 0 && count > 0`) via `enuma_last_touch_down_ns`.
- `package/power/EnumaFreqOptPolicy.h`, `EnumaCpuFreq.cpp`, `test_freq_opt.c`:
  - Pure touch no longer enters `full_boost` or wakes Prime; initial `DOWN` gives a gentle `48 ms` Silver/Gold `55%` start.
  - Added `enuma_half_frame_rush_state` (`4.17 ms` budget): arms on GPU submit, cancels on flip complete, boosts Gold/Prime on overrun.
  - Pure `touch_boost` on GPU starts gently at `L4` (instead of locking `L7`); `L7` reserved for real load / `miss_boost` / `hurry_boost` / `disp_wait_boost` / `wake_boost`.
  - DDR touch scroll stays `ENUMA_DDR_TIER_MID`; `TIER_HIGH` reserved for boot/launch/miss/rush/video/high util.

## 2. Host Verification Gates (`run-build.sh --verify`)
- `bk check inputs`: `531 unique files, 0 failures, 0 historical dependencies` — **PASS**
- `bootimg-0.bin`: **`182,534,144 B` (`174 MiB <= 176 MiB`, headroom `2,015,232 B`)** — **PASS**
- Default `enuma-baseband=0`: **PASS**
- `porting-record.py check`: `14 structured areas checked` — **PASS**
- `run_host_c_tests.sh` (ASan+UBSan): **`PASS=36 FAIL=0`** (including new `test_venus_lifecycle`) — **PASS**
- Python `unittest`: **`Ran 108 tests in 1.805s — OK (skipped=2)`** — **PASS**
- Result: **`=== ALL_ENUMA_GATES_PASS ===`**

## 3. Live Device Verification (`<enuma-serial>`, `COM4`)

### 3.1 Frame Rate & Thermal / Power Telemetry
| Scenario | avg fps | p50 | p95 | p99 | >33.3 ms | Post-swipe State |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| Home 10-swipe (`#75`) | **100.4 fps** (9.95 ms) | **8.34 ms** | 29.59 ms | 32.29 ms | **1** | `CPU=1804/2419/844 L3=300 \| GPU lvl=1 \| DDR active=0` |
| Bilibili 8-swipe | **91.9 fps** (10.87 ms) | **8.36 ms** | 29.83 ms | 34.77 ms | **4** | `CPU=1804/2419/844 \| GPU lvl=1 \| T=59/45/29°C th=0 \| DDR active=0` |
| Douyin 8-swipe | **89.2 fps** (11.20 ms) | **8.83 ms** | **15.60 ms** | 40.10 ms | **4** | `CPU=1804/2419/844 \| GPU lvl=1 \| T=59/45/29°C th=0 \| DDR active=0` |

- 60 s Home continuous swipe anti-baking check: Prime parks cleanly at **`844 MHz`**, GPU returns to **`lvl=1`**, DDR drops to **`active=0` (`boost_votes=3..7`)**, `BATT_FG m_soc=100%`, `m_ma=0 mA` (idle) / `+212 mA` (charging), `m_t=26–29°C`, zero thermal lockup.

### 3.2 Peripherals Zero-Regression
- `PROF_CS4K`: `bytes=9928704 cache_hits=28 cache_misses=0 cache_writes=0`
- `GPU_REC`: `n=0 ok=0 fail=0 fault=0x0,0x0,0x0,0x0,0x0`
- `BO_RECLAIM`: `enq=201 drn=201 sync=0 cur=0 maxd=5 maxkib=29944 inflightkib=0`
- `VENUS`: `st=3 err=0 fw=1974900 irq=3 hfi=ok smmu=0 ctrl=0x40000001 sfail=0x0/0x0`
- `AUDIO`: `st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0 AUDIO_OTP ok=8/8 AUDIO_HALO ok=8/8 AUDIO_GLINK reuse=1885 txd=1885 txo=0 fatal=0`
- `UFS`: `hci=0x300 hw=0x40020000 sense=0x0 async_r=541736 async_w=68214 async_pk=31`
- `Wi-Fi`: associated & DHCP lease acquired (SSID/BSSID/MAC redacted)
