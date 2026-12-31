# 2026-12-31 Wave 2 Observation (`#7`, `#34`, `#66`, `NativeMetal`/`vt-direct`, LCD 60/120 Hz, `#23` PDC/QRTR)

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma`, `<enuma-serial>`, SM8250-AC, iPadOS 17.7.11 `21H461`, arm64, 4 KiB page)
- **Branch**: `UniXNU-enuma` `main` (no feature branches, local commit only; `UniXNU-sm8250-common` unchanged at `da11eff`)
- **Boot image**: `out/current/bootimg-0.bin` = **`182,534,144 B` (`174 MiB <= 176 MiB`, headroom `2,015,232 B`)**
- **Defaults preserved**: `enuma-baseband=0`, `M1=NO`, `HAS_16BIT_ASID` NOT re-enabled, `ls_opt=1`
- **Flashing**: `fastboot -s <enuma-serial> getvar product == enuma` → `fastboot boot` only (never touched `boot_a`)

## 1. Stage 1 — `#34` DWC3 Two-Level Recovery + `#7` `.csstore`
- Created `package/usb/EnumaDwc3RecoveryCore.h`: bounded two-level enumeration stall recovery (`STALL=3s`, `COOLDOWN=5s`, `MAX_L1=2`, `MAX_L2=2`). Never triggers during configured idle, VBUS off, or suspend.
- Added `sm8250_dwc3_soft_reconnect()` (Level 1) and `sm8250_dwc3_reinit_controller()` (Level 2) in `package/usb/Sm8250Dwc3.{h,c}`.
- Wired `g_dwc3_rec_state` into `package/usb/EnumaUsbCdc.cpp` poll loop and exported `rec=%u/%u` in `COM4` `USB` status line.
- Added ASan+UBSan unit test in `package/usb/tests/test_dwc3.c` covering VBUS-off/suspend/idle guards, L1→L2 escalation, cooldown, bounded stop, and reset-on-configured.
- Live result: **`USB ev=4288 tx=47014 rx=723 rst=1 disc=0 vd=0 rec=0/0`** — zero false disconnects or recoveries.
- `#7` `.csstore` / `/Applications`: `COM4 ls /Applications` verified **29/29** system `.app` bundles online (`PROF_CS4K bytes=9928704 cache_hits=28 cache_misses=0 cache_writes=0`). Default remains `ls_opt=1` pending full icon-grid dual-reboot screenshot review.

## 2. Stage 2 — `#66` Cold-Start Timeline & `launch_boost` Renewal
- Added `enuma_cpufreq_should_renew_launch()` in `package/power/EnumaFreqOptPolicy.h` (wired in `EnumaCpuFreq.cpp`, unit-tested in `package/power/test_freq_opt.c`): smoothly renews `launch_boost` during active FairPlay decryption, `cs4k` bursts, or sustained UFS reads with active launch / high Prime utilization, and releases cleanly to idle afterward.
- Live `PROF_FP` telemetry across cold-launch + swipe session: `req=5852 req_pg=5852 cl_pg=187264 fault_us=1658458` (1.66 s fault wait), `dec_pg=30225 dec_us=71082` (**71 ms** pure EL1 hardware AES decryption).
- **Douyin / Bilibili 120 Hz A/B Improvement (Wave 2 vs Wave 1)**:
  | Scenario | avg fps | p50 | p95 | p99 | >33.3 ms | low1% |
  | --- | ---: | ---: | ---: | ---: | ---: | ---: |
  | Douyin 8-swipe (Wave 2) | **100.3 fps** (9.96 ms) | **8.33 ms** | **16.92 ms** | **17.40 ms** | **0** | 51.2 fps |
  | Douyin 8-swipe (Wave 1) | 89.2 fps (11.20 ms) | 8.83 ms | 15.60 ms | 40.10 ms | 4 | 21.9 fps |
  | Bilibili 8-swipe (Wave 2) | **95.1 fps** (10.51 ms) | **8.45 ms** | **19.42 ms** | **29.60 ms** | **1** | 28.6 fps |
  | Bilibili 8-swipe (Wave 1) | 91.9 fps (10.87 ms) | 8.36 ms | 29.83 ms | 34.77 ms | 4 | 22.5 fps |

## 3. Stage 3 — `NativeMetal` 4K Audit & `vt-direct=1` Coverage Stats
- **`NativeMetal` 4K**: Read-only check confirmed `.cache/firmware/adreno/gpuaddon-nativemetal.bin` (`28,811,032 B`) is cached locally, and read-only references `nx789j-hakios-ios26/patches/gpu2/{g62-w68-mmap-metallib.patch,g63-w69-wuwa-pso-opt.patch}` are present. No macOS Mach-O rebuild toolchain exists on this WSL host, so the signed 4K bundle was left intact without risking ABI regression.
- **`vt-direct=1` zero-copy coverage telemetry**:
  - Added pure C11 classifier `package/video/EnumaVtDirectCore.h` and ASan+UBSan test `package/video/test_vt_direct.c` (added to `scripts/run_host_c_tests.sh`, covered by CI).
  - Wired `enuma_vt_direct_diag[8]` into `package/video/VtHost.cpp` (removed unused `surfaceFits` wrapper) and printed `VT_DIRECT att=... ok=... fb=... (rpc=... fmt=... lay=... map=... dis=...) hit=...%` in `COM4 venus`.
  - Live `COM4 venus` verified output: `VENUS st=3 err=0 fw=1974900 irq=3 hfi=ok smmu=0 ctrl=0x40000001 sfail=0x0/0x0`, `VT_DIRECT att=0 ok=0 fb=0 (rpc=0 fmt=0 lay=0 map=0 dis=0) hit=0%` (automated tap/swipe stayed on feed UI without starting a decoded stream; ready for direct video-session hit-rate capture).

## 4. Stage 4 — LCD 120→60 Hz DTB Audit & `#23` SDX55M `PDC` / QRTR
- **LCD 60/120 Hz DTB Evidence (`sm8250-xiaomi-enuma.dtb`, read-only)**:
  - Panel node `"xiaomi m82 42 02 0b video mode dual dsi dphy panel"` declares:
    - `qcom,dsi-supported-dfps-list = <0x78 0x3c>` (**120 Hz and 60 Hz**)
    - `qcom,mdss-dsi-pan-fps-update = "dfps_immediate_porch_mode_vfp"` (**VFP dynamic porch adjustment without PLL reload**)
    - `qcom,mdss-dsi-pan-enable-dynamic-fps;`
    - Active `timing@0`: `qcom,mdss-dsi-v-front-porch = <0x1a>` (26), `qcom,mdss-dsi-panel-framerate = <0x78>` (120 Hz)
  - No blind MMIO writes applied in this pass; safe VFP prototype can be evaluated in a dedicated display test cycle.
- **`#23` SDX55M `PDC_LIST_CONFIGS` TLV `0x10` + Full QRTR Service Table** (single temporary `enuma-baseband=1` boot, then restored to default `0`):
  - Added `sdx55_probe_encode_pdc_list()` with TLV `0x10` (`config_type`: `0=HW`, `1=SW`) in `package/baseband/Sdx55QmiLoc.{h,c}` + unit test in `package/baseband/test_gnss_loc.c`.
  - Expanded `g_qrtr_srv_svcs[16]` → `g_qrtr_srv_svcs[64]` in `package/baseband/EnumaBasebandDriver.cpp`.
  - Live redacted output (NO IMEI/ICCID/IMSI/coordinates):
    - **43 QRTR services discovered** (previously truncated at 16): `0x42,0x22,0xffe4,0x24,0x2b,0xf,0x31,0x11,0x14,0x15,0x16,0x17,0x18,0xe,0x138b,0x4c,0xe4,0x37,0xc,0x32,0x9,0x3,0xa,0x2f,0xb,0x19,0x1,0x4,0x1a,0x8,0x4d,0x2a,0x2,0x5,0x30,0x44,0x49,0x4e,0x1d,0x7,0x4b,0x4a,0x10`.
    - `QMI_PROBE dms_rev=1/75 op=1/3 off=0x0000/0 set_op=0/0 cap=1/4/2 pdc=1/17/0 sim=1/1/1 app=2/1/0 nas_reg=1/0/0 rssi=1/-128` (`PDC_LIST_CONFIGS` returned `err=17` `QMI_ERR_MISSING_ARG` with TLV `0x10` alone — further `PDC` TLV analysis needed in next baseband pass).
    - `GNSS st=0 -> st=3 (lease=1, run=1/0, tx=4, rx=4/9, last=0x0022/0, ind=0x0024, errs=0/0/0/0/-) -> stop -> st=0 (run=1/1, tx=5, rx=5/13, errs=0/0/0/0/0)` — zero regression.
    - `AMSS M0` rock-solid: `bar0_bad=0, st=0x201, rdy=1`.

## 5. Stage 5 — Peripherals Zero-Regression & 7 WSL Gates
- `GPU_REC n=0 ok=0 fail=0 fault=0x0,0x0,0x0,0x0,0x0`
- `BO_RECLAIM enq=188 drn=188 sync=0 cur=0 maxd=8 maxkib=16828 inflightkib=0`
- `VENUS st=3 err=0 fw=1974900 irq=3 hfi=ok smmu=0 ctrl=0x40000001 sfail=0x0/0x0`
- `AUDIO st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0 AUDIO_OTP ok=8/8 AUDIO_HALO ok=8/8 AUDIO_GLINK reuse=2610 txd=2610 txo=0 fatal=0`
- `UFS hci=0x300 hw=0x40020000 sense=0x0 async_r=510461 async_w=36094 async_pk=31`
- `BATT_FG m_soc=100% m_ma=0 mA (neutral/full), m_t=29–31°C`
- Final `run-build.sh --verify` (with restored default `enuma-baseband=0`): **`=== ALL_ENUMA_GATES_PASS ===`** (`bootimg-0.bin = 182,534,144 B / 174 MiB <= 176 MiB`, `bk check inputs 531/0`, `porting-record 14 areas`, Host C ASan+UBSan `PASS=37 FAIL=0`, Python `unittest` `Ran 108 tests OK (skipped=2)`).
