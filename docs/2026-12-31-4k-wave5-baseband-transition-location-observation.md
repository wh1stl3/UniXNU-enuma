# Wave 5 Observation Report: Baseband PDC/DMS, Transition Animation, Location Services & `#72` Alignment

- **Date**: 2026-12-31
- **Target**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB page)
- **Baseline HEAD**: `30bc464` (Wave 4h)
- **Image Size**: `182,534,144 B` (`174.08 MiB <= 176 MiB`)
- **Final Default Switches**: `enuma-baseband=0`, `M1=NO`, `ls_opt=0`, `enuma-cs35-halo=0`, `gpu-bo-contig=0`
- **Wave 4h Audio & `#22` Camera**: Strictly untouched (`>> 1` pre-TDM pad and `AMP_GAIN_CTRL=0x0C` preserved; zero camera edits)
- **Host C Unit Tests**: `PASS=38 FAIL=0` (added `test_audio_lowlat_fsm`, updated `test_gnss_loc` for PDC `0x0022`/`0x0024` RESP+IND)
- **Privacy & Media Hygiene**: Strictly zero IMEI/ICCID/IMSI/phone/cell-ID/lat-lon PII; `REMAINING_MEDIA=0`, `TRACKED_MEDIA=0`, `WNO_ADDED=0`

---

## Executive Summary

| Target | Scope | Outcome | Key Evidence |
| --- | --- | --- | --- |
| **Target 1 (`#23`)** | SDX55M 5G Baseband PDC `err=17` & `DMS op=3 OFFLINE` | **PDC fixed & root cause identified; default `enuma-baseband=0` restored** | Swapped PDC msg IDs fixed (`GET_SELECTED=0x0022`, `LIST_CONFIGS=0x0024`). Live: `pdc=1/1/1 pdc_ind=1/0` (`count=1`), `pdc_sel=1/0/1/0/1` (`has_active=0, has_pending=1`). `DMS`: `op=1/3`, `bb online -> set_op=1/52 (DEVICE_NOT_READY)`, `bb op 4 (RESET) -> set_op=1/0` (actual reset). `GNSS` zero regression: `st=0 -> 3 -> 0`, `tx=5 rx=5/8`, `errs=0/0/0/0/0`. |
| **Target 2 (`#42`)** | App-to-Home transition animation + `16:10` warm-launch stretch | **Bilibili→Home significantly improved; `#77` idle zero regression; `16:10` root cause confirmed** | Bilibili→Home: `p99` **`31.04 ms -> 16.81 ms` (`-45.8%`)**, `low1` **`25.5 -> 38.1 fps` (`+49.4%`)**, `jank33` **`2 -> 0`**. Settings→Home (warm, non-Venus): `p50` `8.36–8.38 -> 8.33 ms`, `p99` `35.14–39.14 -> 40.64–40.79 ms` (SpringBoard snapshot switch). Idle: `GPU lvl=1`, `m_ma=+58 mA`, `T=63/50/30 th=0`, `fsr=0x0`. `16:10` stretch confirmed userspace SpringBoard/SplashBoard snapshot scaling. |
| **Target 3 (`#16` & `#72`)** | Location Services live UI + `#72 M9` low-latency audio + `NativeMetal` PR `#137/#140` | **`#16` live verified ON; `#72 M9` landed; PR `#137/#140` deferred (assessed)** | `Settings → 隐私与安全性 → 定位服务` live verified ON with full app permissions list (temp snaps deleted). Added pure-C11 `package/audio/EnumaAudioLowLat.h` (4→2→3 periods adaptive queue, unit-tested). `NativeMetal` PR `#137/#140` superseded by `pso-v2` (`edba70a`). |

---

## 1. Target 1 (`#23`): SDX55M 5G Baseband PDC & DMS

### 1.1 Root Cause of `PDC_LIST_CONFIGS` `err=17 (MISSING_ARG)`
Two bugs were found in `package/baseband/Sdx55QmiLoc.h` and `Sdx55QmiLoc.c`:
1. **Swapped QMI PDC message IDs**: `SDX55_PDC_MSG_LIST_CONFIGS` was defined as `0x0022` (actually `QMI_PDC_GET_SELECTED_CONFIG`, which requires mandatory TLV `0x01` `uint32_t config_type`). Sending only optional TLV `0x10` caused SDX55M to return `err=17 (QMI_ERR_MISSING_ARG)`.
   - Corrected to: `GET_SELECTED_CONFIG = 0x0022`, `SET_SELECTED_CONFIG = 0x0023`, `LIST_CONFIGS = 0x0024`, `ACTIVATE_CONFIG = 0x0027`.
2. **Missing asynchronous `IND (0x04)` decoding**: QMI PDC returns only the result code TLV `0x02` in `RESP (0x02)`; the actual list/selection status arrives in `IND (0x04)` (`0x0022` IND: TLV `0x01` `ind_err`, `0x10` active present, `0x11` pending present; `0x0024` IND: TLV `0x01` `ind_err`, `0x11` `num_configs`).

### 1.2 Code Changes (Strictly Sanitized, Zero PII)
- `package/baseband/Sdx55QmiLoc.h` / `Sdx55QmiLoc.c`: Fixed message IDs; added `sdx55_probe_encode_pdc_get_selected()`, `sdx55_probe_decode_pdc_get_selected_resp()`, `sdx55_probe_decode_pdc_get_selected_ind()`, and `sdx55_probe_decode_pdc_list_ind()`. Never logs or copies raw config IDs.
- `package/baseband/EnumaBasebandDriver.cpp`: Probes both `0x0022` (HW/SW) and `0x0024` (empty payload + optional TLV `0x12`), decodes both `RESP` and `IND` frames, and expands `enuma_baseband_request_op_mode()` to accept modes `0/1/2/4` (allowing `OFFLINE -> RESET` testing).
- `package/usb/EnumaUsbCdc.cpp`: Added `bb op <0|1|2|4>` debug command.
- `package/baseband/test_gnss_loc.c`: Added ASan+UBSan assertions for `0x0022` & `0x0024` encoding and `RESP`/`IND` redacted decoding (verifying raw sentinel bytes never appear in formatted telemetry).

### 1.3 Live Hardware Telemetry (Temporary `enuma-baseband=1`, Restored to `0` Afterwards)
- **Round 1 (`0x0024` with TLV `0x10` + `0x12`, then `bb op 4`)**:
  - `BB st=8 rc=0 vid=0x030617cb ee=2 mst=2 rdy=1 bar0_bad=0`, `BB_DATA ip_hw0=1/0 dms=3:71 loc=3:82`
  - `PDC_GET_SELECTED_CONFIG (0x0022)`: **`pdc_sel=1/0/1/0/1`** (RESP `valid=1 err=0`, IND `valid=1`, **`has_active=0, has_pending=1`**)
  - `PDC_LIST_CONFIGS (0x0024)` (with TLV `0x10`): `pdc=1/1/0 pdc_ind=0/0` (`err=1 MALFORMED_MSG`)
  - `DMS`: `op=1/3 off=0x0000/0 cap=1/4/2 sim=1/1/1 app=2/1/0`
  - `bb online` (`OFFLINE -> ONLINE`): `set_op=1/52 (DEVICE_NOT_READY)`
  - `bb op 4` (`OFFLINE -> RESET`): **`set_op=1/0 (SUCCESS)`**, modem executed reset (`st=0xffffffff ltssm=0x905 bar0_bad=1`)
- **Round 2 (`0x0024` empty payload + optional TLV `0x12` only, GNSS run before any reset)**:
  - `PDC_LIST_CONFIGS (0x0024)`: **`pdc=1/1/1 pdc_ind=1/0`** (empty payload succeeded via async `IND`, `err=0`, **`count=1`**)
  - `PDC_GET_SELECTED_CONFIG (0x0022)`: **`pdc_sel=1/0/1/0/1`** (`has_active=0, has_pending=1`)
  - **`GNSS` zero regression**:
    - Idle: `GNSS st=0 lease=0 disp=1 run=0/0 tx=0 rx=0/0 errs=-/-/-/-/-`
    - Started: `GNSS st=3 lease=1 disp=1 run=1/0 tx=4 rx=4/5 last=0x0022/0 ind=0x0024 errs=0/0/0/0/-`
    - Stopped: `GNSS st=0 lease=0 disp=1 run=1/1 tx=5 rx=5/8 last=0x0023/0 ind=0x0024 errs=0/0/0/0/0`
  - Baseband power note: with `enuma-baseband=1` active, battery current was `m_ma=-331 mA` (`m_soc=75%`).
- **DMS `op=3 OFFLINE` Root Cause Evidence**:
  - SDX55M accepts control-plane commands (`bb op 4 -> set_op=1/0`), detects USIM (`sim=1/1/1 app=2/1/0`), and exposes 43 QRTR services (`0x10`, `0x24`, `0x42`, etc.).
  - However, `pdc_sel` confirms **`has_active=0, has_pending=1`**, `BB_RMTFS` has `req=0 ann=-1`, `BB_TFTP` has `req=0`, and `SERVREG_NOTIF (0x42)` / `modemr.jsn` is not yet serviced. Activating the pending config (with proper EFS/RMTFS/TFTP backing) is the next prerequisite to break out of `op=3 OFFLINE`.
- **Default Restored**: `enuma-baseband=1` was immediately removed from `profiles/enuma/boot_args.json` (`git diff profiles/enuma/boot_args.json` empty; SHA-256 restored to `3c802bde6412`).

---

## 2. Target 2 (`#42`): App-to-Home Transition Animation & `16:10` Stretch

### 2.1 Root Causes Found & Fixed
1. `package/power/EnumaCpuFreq.cpp`: `burst_touch` was hardcoded `false`, causing `venus_playing` to drop its `!touch_only` exclusion and cap CPU to `50%/35%/15%` during swipe-up and for `1000 ms` after Venus stopped. Fixed to `venus_playing = venus_active_now && !touch_only && !launch_boost;` and shortened `venus_active_until_ns` tail `1000 ms -> 350 ms`.
2. `package/gpu/EnumaGpuStage1.cpp`: `touch_boost_active` expired at `550 ms` while `venus_active_until_ns` lingered `1000 ms`, clamping GPU to L4 mid-flight during video-to-Home transitions. Shortened tail `1000 ms -> 350 ms` and added `touch_grace_1s` (`1000 ms` after `last_touch_ns`) for `suppress_video_boost = gpu_venus_playing && !touch_grace_1s`.
3. `profiles/enuma/binding_display.py`: `_steady_60/_30/_24` suppressed `enuma_last_frame_miss_ns` for up to 8 dropped frames during interactive transitions out of 60/30 fps apps. Bypassed and reset `_steady_*` when `enuma_last_touch_ns` is within `900 ms`.

### 2.2 Baseline A (`30bc464`) vs Treatment B (Default `enuma-baseband=0`)

| Scenario | Run | `n` | `avg` fps (`ms`) | `low1` fps (`ms`) | `p50` | `p95` | `p99` | `jank8/16/33` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Bilibili → Home** | Baseline A | 123 | 105.8 (9.44) | 25.5 (39.16) | 8.36 ms | 12.71 ms | **31.04 ms** | 64/4/**2** |
| **Bilibili → Home** | Treatment B | 217 | **109.9 (9.09)** | **38.1 (26.19)** | **8.34 ms** | 14.30 ms | **16.81 ms** | 115/5/**0** |
| Settings → Home | Baseline A R1 | 111 | 101.2 (9.87) | 21.1 (47.37) | 8.36 ms | 13.66 ms | 35.14 ms | 60/4/3 |
| Settings → Home | Baseline A R2 | 118 | 97.3 (10.27) | 20.8 (47.90) | 8.38 ms | 14.76 ms | 39.14 ms | 64/6/3 |
| Settings → Home (warm) | Treatment B R1 | 113 | 100.1 (9.98) | 22.6 (44.21) | **8.33 ms** | 14.58 ms | 40.79 ms | 58/5/4 |
| Settings → Home (warm) | Treatment B R2 | 116 | 99.3 (10.06) | 21.8 (45.73) | **8.33 ms** | **12.07 ms** | 40.64 ms | 66/5/4 |

- **Bilibili → Home delta**: `p99` **`-45.8%`** (`31.04 -> 16.81 ms`), `low1` **`+49.4%`** (`25.5 -> 38.1 fps`), `jank33` **`2 -> 0`**.
- **Settings → Home (warm, non-Venus)**: `p50` slightly improved (`8.36–8.38 -> 8.33 ms`), `p95` R2 improved (`14.76 -> 12.07 ms`); residual `~40 ms` spike is a non-Venus SpringBoard snapshot handoff.
- **`#77` Idle Power / Safety Zero Regression**:
  - Baseline A idle: `m_soc=74%`, `m_ma=+46 mA`, `m_t=29°C`, `GPU lvl=1 busy=0`, `T=62/47/29 th=0`.
  - Treatment B idle: `m_soc=75%`, **`m_ma=+58 mA`**, `m_t=30°C`, **`GPU lvl=1 busy=0`**, `GPU_SMMU fsr=0x0`, `T=63/50/30 th=0`.

### 2.3 Warm-Launch `16:10` Stretch Investigation
- IOMFB/DPU operates in pure 1:1 `1600×2560` scanout with zero hardware scaling (`fb-logical-w/h` and `dpu-scale` unset; `display-scale=2` yields `800×1280 pt`).
- There is **no safe kernel/IOMFB fix** for warm-launch aspect distortion: the stretch originates in userspace SpringBoard/FrontBoard/SplashBoard scaling cached launch snapshots into the `800×1280 pt` container because iPadOS 17.7.11 has no native `16:10` asset table entry.

---

## 3. Target 3 (`#16` & `#72`): Location Services & Low-Cost Alignment

### 3.1 `#16` Location Services Live UI Verification
- Verified live on Wave 4h (`30bc464`) via strict CRC32 `COM4 snap --mode preview` (all temporary PNGs subsequently deleted, `REMAINING_MEDIA=0`):
  - `设置 → 隐私与安全性` displays **`定位服务`** with status **`打开`**.
  - Opening `定位服务` displays: green ON toggle, `位置提醒`, `共享我的位置`, and the full app permissions list (`轻App`, `安兔兔评测`, `哔哩哔哩HD`, `提醒事项`, `天气`, `相机`, `语音备忘录`, `App Store`, `Safari浏览器`, `Siri`, `系统服务`).
  - No missing capability bit or UI corruption; `#16` is ready to close.

### 3.2 `#72 M9` Adaptive Low-Latency Audio (Implemented)
- Added pure-C11 `package/audio/EnumaAudioLowLat.h` and wired only `target_in_flight` into the pacing loop in `package/audio/EnumaAudioDriver.cpp` (reading `native_gpu_dcvs[2]` via `weak_import`).
- Policy: normal `4` periods (`40 ms` Q6ASM + `30 ms` lead ≈ `70 ms`), drops to `2` periods (`20 ms` + `30 ms` ≈ `50 ms`) after `500` periods (`~5 s`) of `gpu_busy_pm >= 250`, backs off to `3` periods on `>= 2` underruns inside a `5 s` window, and recovers after `15 s` clean.
- **Zero impact** on Wave 4h `-6.02 dB` pre-TDM digital pad (`>> 1`) or `AMP_GAIN_CTRL=0x0C` analog gain.
- Covered by new host C11 ASan+UBSan test `test_audio_lowlat_fsm` in `package/audio/test_audio.c`.

### 3.3 `#72 M8` `NativeMetal` PR `#137/#140` Quantitative Assessment
- PR `#137` (`pso-v1`) previously hung A650 (`rbbm=0xe71015`) and is superseded by `wh1stl3/NativeMetal` `pso-v2` (`edba70a` / `e2de9e2`).
- Integrating PR `#137/#140` into a kernel-only wave carries high GPU hang risk with zero benefit over the already-deployed `pso-v2` cache. **Recommendation: defer / keep `wh1stl3/NativeMetal` `pso-v2`.**
