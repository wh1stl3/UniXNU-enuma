# Wave 6 Observation Report: Baseband RMTFS/TFTP/PDC Activate & Phase 2 `2D Face ID` Core

- **Date**: 2026-12-31
- **Target**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB page)
- **Baseline HEAD**: `2df473d` (Wave 5)
- **Image Size**: `182,534,144 B` (`174.08 MiB <= 176 MiB`)
- **Final Default Switches**: `enuma-baseband=0`, `M1=NO`, `ls_opt=0`, `enuma-cs35-halo=0`, `gpu-bo-contig=0`
- **Wave 4h Audio & `#22` Camera**: Zero changes vs Wave 5 (`2df473d`); Wave 4h `-6.02 dB` pre-TDM pad (`>> 1`), `AMP_GAIN_CTRL=0x0C`, and `package/camera/` strictly untouched
- **Host C Unit Tests**: `PASS=39 FAIL=0` (added `test_faceid_core`, expanded `test_gnss_loc` with `PDC_ACTIVATE_CONFIG 0x0027` RESP+IND)
- **Privacy & Media Hygiene**: Strictly zero IMEI/ICCID/IMSI/phone/cell-ID/lat-lon PII; zero physical modem/persist partition writes; `REMAINING_MEDIA=0`, `TRACKED_MEDIA=0`, `WNO_ADDED=0`

---

## Executive Summary

| Target | Scope | Outcome | Key Evidence |
| --- | --- | --- | --- |
| **Target 1 (`#23`)** | `BB_RMTFS`/`BB_TFTP`/`SERVREG_NOTIF (0x42)` + `PDC_ACTIVATE_CONFIG (0x0027)` + `DMS op=3 OFFLINE` | **Completed; `0x0027` succeeded (`err=0`), next blocker pinpointed; default `enuma-baseband=0` restored** | Root cause of `BB_RMTFS req=0 ann=-1` & `BB_TFTP req=0` confirmed (SDX55M `apps.mbn` owns `0x0E` & `0x138b`). Added `0x0027` REQ/RESP/IND + `bb pdc-act [hw|sw]` + `sr42`. Live: **`pdc_act=1/0/1/0 sr42=1`**, `pdc_sel` stayed `1/0/1/0/1 (has_active=0, has_pending=1)`, `bb online -> set_op=1/52 (DEVICE_NOT_READY)`. `GNSS` zero regression: `st=0 -> 3 -> 0`, `tx=5 rx=5/8`, `errs=0/0/0/0/0`. |
| **Target 2 (`#45`)** | Phase 2 `2D Face ID` foundation (zero passcode regression) | **Pure-C11 core + ASan/UBSan test + kernel diag guard landed & verified** | Added `package/keystore/EnumaFaceIdCore.h` & `test_faceid_core.c` (Pearl lockout states, `>= 5`-fail lockout, 128-D Q15 cosine matcher, framed wire codec). Live: **`FACEID en=0 state=0 tpl=0 fail=0`**, **`AKS init=1 has_pw=0 locked=0 sls=3 bypass=0 gen=2`**, **`ACM_IO miss=0`**, zero AMFI kills. |
| **Target 3 (Guard)** | Full-stack zero regression (`enuma-baseband=0`) | **All green** | Steady idle: **`GPU lvl=1 busy=0`**, **`GPU_SMMU fsr=0x0`**, `T=67/52/31 th=0`, **`m_ma=+99 mA` (`m_soc=73%`)**, `DPU_DIRECT flips=123 mfail=0 slow=0`, `DPU_IDLE hz=120 drops=0`. |

---

## 1. Target 1 (`#23`): SDX55M 5G Baseband Dependency Chain & `PDC_ACTIVATE_CONFIG`

### 1.1 `BB_RMTFS`, `BB_TFTP`, and `SERVREG_NOTIF (0x42)` Root Causes
1. **`BB_RMTFS` (`seed=0/0/0/0 req=0 ann=-1`)**:
   - `EnumaBasebandDriver.cpp:1913-1915` intentionally skips `bb_init_ram_rmtfs()` because SDX55M's own `apps.mbn` already publishes QMI `RMTFS (0x0E)` and `RFSA (0x0F)` in the 43-service QRTR table, and Sahara read-only EFS preload (`mdm1m9kefs1/2/3`, IDs `16/17/20`) already transfers 65 chunks (`2,096,680 B` each).
   - Announcing a competing AP-side `0x0E` server would conflict with `apps.mbn` unless the modem actively issues `NEW_LOOKUP(0x0E)`. Physical `modemst1`/`modemst2`/`fsg`/`persist` partitions are never written.
2. **`BB_TFTP` (`req=0`)**:
   - `Sdx55Tftp.h` binds service `0x1000` (used by integrated SoC modems like SM8550 `tqftpserv`). External PCIe SDX55M instead publishes `0x138b` (`5003`) locally from `apps.mbn` and never emits `NEW_LOOKUP(0x1000)`.
3. **`SERVREG_NOTIF (0x42)`**:
   - SDX55M publishes `0x42` (`sr42=1` observed live on hardware), while `0x40` (`SERVREG_LOC`) is absent. Added read-only `servreg_seen` tracking in `sdx55_probe_summary`.

### 1.2 `PDC_ACTIVATE_CONFIG (0x0027)` Implementation & Tests
- `package/baseband/Sdx55QmiLoc.h` / `Sdx55QmiLoc.c`: Implemented `sdx55_probe_encode_pdc_activate()` (`msg_id=0x0027`, mandatory TLV `0x01` `uint32_t config_type` `0=HW`/`1=SW`, omitting ambiguous optional TLVs), `sdx55_probe_decode_pdc_activate_resp()` (`RESP 0x02`, TLV `0x02`), and `sdx55_probe_decode_pdc_activate_ind()` (`IND 0x04`, TLV `0x01`). Never copies or logs raw config IDs or tokens.
- `package/baseband/EnumaBasebandDriver.cpp` & `package/usb/EnumaUsbCdc.cpp`: Tracked `g_pdc_srv` (`0x24`), added `bb pdc-act [hw|sw]` command, and automatically refreshed `PDC_GET_SELECTED_CONFIG (0x0022)` + `DMS`/`NAS` upon `ind_valid && ind_err == 0`.
- `package/baseband/test_gnss_loc.c`: Added ASan+UBSan coverage for `0x0027` HW/SW/invalid/truncated encode, `RESP`/`IND` decode, and anti-leak assertions (verifying sentinel bytes never appear in formatted output). Expanded `test_probe_redaction` buffer from `160B` to `256B` for the added `pdc_act=` and `sr42=` fields.

### 1.3 Live Hardware Telemetry (Temporary `enuma-baseband=1`, Restored to `0` Afterwards)
- **Initial**: `BB st=8 rc=0 vid=0x030617cb ee=2 mst=2`, `BB_SAH_EFS id16/17/20=1:65:2097152:2096680`, `pdc=1/1/1 pdc_ind=1/0 pdc_sel=1/0/1/0/1 pdc_act=0/0/0/0 sr42=1`.
- **`GNSS` zero regression (before any activation/reset)**:
  - Started: `GNSS st=3 lease=1 disp=1 run=1/0 tx=4 rx=4/5 last=0x0022/0 ind=0x0024 errs=0/0/0/0/-`
  - Stopped: `GNSS st=0 lease=0 disp=1 run=1/1 tx=5 rx=5/8 last=0x0023/0 ind=0x0024 errs=0/0/0/0/0`
- **`bb pdc-act sw` & `bb pdc-act hw`**:
  - **`pdc_act=1/0/1/0 sr42=1`** — both `RESP` and `IND` returned **`QMI_ERR_NONE (0)`**.
  - Automatic re-query showed `pdc_sel=1/0/1/0/1` (`has_active=0, has_pending=1`).
- **`bb online`**:
  - Returned **`set_op=1/52 (QMI_ERR_DEVICE_NOT_READY)`**, `DMS op=1/3 off=0x0000/0`, `cap=1/4/2`, `sim=1/1/1 app=2/1/0`.
- **Battery during baseband test**: `m_soc=73%`, `m_ma=+152 mA`, `m_t=32°C`.
- **Exact Next Blocker**: SDX55M accepts `PDC_ACTIVATE_CONFIG (0x0027)` with `err=0`, so the blocker is no longer QMI encoding. Committing `pending -> active` and leaving `op=3 OFFLINE` requires modem-side MCFG commit/restart coordination with `SERVREG_NOTIF (0x42)` / `apps.mbn` local RFS (`0x0E`/`0x138b`).
- **Default Restored**: `enuma-baseband=1` was immediately removed from `profiles/enuma/boot_args.json` (`git diff profiles/enuma/boot_args.json` empty; SHA-256 restored to `3c802bde6412`).

---

## 2. Target 2 (`#45`): Phase 2 `2D Face ID` Foundation

### 2.1 Architecture & Probe
- Live read-only probe of 21H461 system volume confirmed `/usr/libexec/biometrickitd`, `/usr/lib/libBKDM*.dylib`, `com.apple.biometrickitd*.plist`, and `BiometricSupport.framework` are absent from the probed paths on `iPad7,1`.
- Existing `enuma` keystore (`EnumaPasscodeCore.h/.c`, `MiniAppleCredentialManagerBio.h`) already implements `ENUMA_AKS_SLS_BIO_UNLOCKED (7u)` and `acmCbCanUseBiometry() == false`.

### 2.2 Pure-C11 Core, Tests & Kernel Guard
- Added header-only pure-C11 `package/keystore/EnumaFaceIdCore.h`:
  - Aligned lockout states (`UNAVAILABLE=0`, `BIO_LOCKOUT=4`, `AVAILABLE=8`, `BEFORE_FIRST_UNLOCK=16`);
  - Hard safety gates: disabled by default (`enabled=0`), requires `has_passcode=1` & `unlocked_since_boot=1`, enters `BIO_LOCKOUT` after `5` consecutive failed matches (cleared only by passcode unlock);
  - 128-D Q15 integer cosine matcher (`isqrt64`, no floating point in kernel) + fixed 8-byte wire frame codec (`STATUS`/`ENROLL`/`MATCH`/`CANCEL`/`RESET`) with strict bounds checks.
- Added `package/keystore/test_faceid_core.c` and registered it in `scripts/run_host_c_tests.sh` (ASan+UBSan, `-Wall -Wextra -Werror`; total suites **`38 -> 39`**).
- Instantiated read-only `g_faceid_core` in `package/keystore/NativeKeyStoreEvents.cpp` and exported `enuma_faceid_get_diag(uint32_t out[4])` (displayed in `COM4 aks`). **`acmCbCanUseBiometry()` remains strictly `false`**; existing `AKS`/`ACM_IO` selectors are untouched.

---

## 3. Target 3: Default-Config Full-Stack Zero Regression (`enuma-baseband=0`)

- **`AKS` / `FACEID` Guard**: `AKS init=1 has_pw=0 locked=0 sls=3 bypass=0 gen=2`, `ACM_IO cmds=2 miss=0(r=0) sys=1`, `FACEID en=0 state=0 tpl=0 fail=0`.
- **AMFI / Crash Check**: `klog` reported zero `AMFI` kills, zero `EXC_CRASH`, zero `biometric`/`faceid` errors.
- **Idle Power, GPU, SMMU, Display**:
  - `GPU st=10 pub=1 lvl=1 busy=0 ok=7 err=0 rc=0`, `GPU_SMMU far=0x0 syn0=0x0 syn1=0x0` (`fsr=0x0`);
  - `T=67/52/31 th=0`;
  - `BATT_FG m_ok=1 m_mv=4190 m_ma=+99 mA m_soc=73% m_t=31°C` (net charging);
  - `DPU_DIRECT flips=123 map=3 mfail=0 slow=0 maxus=11813 fb=0`, `DPU_IDLE hz=120 ramp_us=0 drops=0 sw120=0`.
- **Wave 4h Audio & `#22` Camera**: Zero changes vs Wave 5 (`2df473d`).
