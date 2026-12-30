# enuma Rear Camera OV50C40 & Peripheral Hardening Observation (2026-12-31)

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>` / SM8250-AC / iPadOS 17.7.11 `21H461`, arm64 4 KiB)
- **Branches**: `UniXNU-enuma` `main`, `UniXNU-sm8250-common` `main` (local commits only; no push; `enuma/ISSUES.md` untouched)
- **Boot image**: `out/current/bootimg-0.bin` = `182,534,144 B` (`174 MiB <= 176 MiB`, headroom `2,015,232 B`), default `enuma-baseband=0`

## 1. Stage 1 — `#22` Rear Main `OV50C40` RAW10 Live Bring-up

### Root Causes Found & Fixed
1. **Recursive `AppsSmmuLock` self-deadlock (`package/camera/EnumaCameraDriver.cpp`)**:
   - `camera_probe_worker()` already holds `AppsSmmuLock` across its body, while `cam_capture_rear_ov50c40_one_frame()` acquired a nested `AppsSmmuLock` for `cam_smmu_route_ife()` / `cam_smmu_unroute_ife()`.
   - Removed the nested locks in `cam_capture_rear_ov50c40_one_frame()` (matching `cam_capture_front_ov8856_one_frame()`), while keeping `AppsSmmuLock` in the independent `cam_stream_worker_rear_ov50c40()` thread.
2. **SM8250 CSIPHY v1.2.1 3-phase C-PHY lane enable & register table (`package/camera/Sm8250Camss.c`)**:
   - Verified against `cam_csiphy_core.c` and `cam_csiphy_1_2_1_hwreg.h` (`MiCode/Xiaomi_Kernel_OpenSource/elish-r-oss`):
     - `CSIPHY_COMMON_LANE_EN (0x0814)` for 3-phase C-PHY uses **odd bits** `(1 << (2*l + 1))` with no clock lane (`0x2A` for 3 trios), NOT D-PHY even bits (`0x95`).
     - Aligned `csiphy_3ph_v1_2_1_reg` (`aux+0x40..0x48`, trio 1 calibration `0x0A94=0x00`, `0x0A98=0x1F`, `0x0A8C=0xBF`, `b+0x68=0xAC`, `b+0x64=0x33`) and applied `data_rate_delta_table_1_2_1` (`b+0x5C=0x66`, `aux+0x34=0x03`, `b+0x44=0x22`, `b+0x6C=0xAD`).
3. **Probe buffer zeroing & `pkts==0` diagnostic (`package/camera/EnumaCameraDriver.cpp`)**:
   - Fixed partial buffer zeroing (`i += 16u` -> `i += 1u`) so `nz` counts real DMA-written pixels.
   - Added `bus_irq` W1C clear during polling and `pkts==0` fallback diagnostic readback (`OV50C40 0x0100`, `CSIPHY1 STATUS0`, `CSID RDI0_IRQ_STATUS`).

### Live `COM4 cam` Verification
- **Probe**: `CAM st=6 rc=0 pm8008=0x512c0000 front=0x885a rear=0x565043 camss=0x00040800 ldo=0x53 rdy=1`
- **Front `OV8856` (zero regression)**: `CAM_CAP st=7 pll0=0xd8800005 refgen=0x00002004 csid=0x20000001 rxirq=0x00000333 pkts=1234 ecc=0x0 crc=0 hdr=0x002b0802 ife=0x10000001 irq=0x00000011 bytes=2309 mmm=0x130e0f fsr=0x0`
- **Rear `OV50C40` (4096×3072 RAW10 3-trio C-PHY)**:
  - Bring-up boot: `CAM_REAR_CAP st=7 pll0=0xd8800005 refgen=0x00002004 csid=0x20000001 rxirq=0x00400377 pkts=4167 ecc=0x0 crc=0 hdr=0x002b1400 ife=0x10000001 irq=0x00000011 nz=3072 mmm=0x110f0f fsr=0x0`
  - Final hardened boot: `CAM_REAR_CAP st=7 pll0=0xd8800005 refgen=0x00002004 csid=0x20000001 rxirq=0x00400377 pkts=4232 ecc=0x0 crc=0 hdr=0x002b1400 ife=0x10000001 irq=0x00000011 nz=3072 mmm=0x100f0f fsr=0x0`
- **Service**: `CAM_C5 svc=1 ops=0x01020003` (note: automated UI tap into `Camera.app` photo capture was not run in this headless session; no test photos were saved on device).

## 2. Stage 2 — `#63` Peripheral Hardening (5 Groups + Fault-Injection Tests)

| Group | Files Changed | Hardening | Host C ASan+UBSan Test |
| --- | --- | --- | --- |
| 1. 8× `CS35L41` & Audio GLink | `package/audio/Cs35l41Amp.c`, `EnumaAudioDriver.cpp` | `cs35l41_set_power(1)` rolls back `GLOBAL_EN`/`AMP_EN`/`powered` on error or `PUP_DONE` timeout; `cs35l41_set_power(0)` continues best-effort shutdown; `cs35l41_array_set_mute(1)` continues muting remaining amps; `lpass_send_apr_cb()` unlocks `m_lock` around `IOSleep(2u)` and re-checks `glink_ready`. | `test_audio`: `test_cs35l41_rollback_and_continue_on_error` PASS |
| 2. SPMI Buttons & Shared APID | `package/power/EnumaPowerControl.cpp`, `package/touch/EnumaButtonsCore.h`, `EnumaButtonsDriver.cpp` | `g_spmi_irq_reg_lock` guards `g_spmi_irq_slots[apid]` registration (returns `-16` on active conflict); `irq_mode` requires BOTH PON and VOLUP registration and falls back to polling if `enuma_spmi_irq_diag[0] & 0x80000000u` mask-out triggers. | `test_buttons`: `8/8` PASS |
| 3. `BQ25970` PPS Exit | `package/power/Pm8150bPdPhy.h`, `EnumaBattery.cpp` | `enuma_pps_disable_pumps_checked()` disables slave before master with bounded retries; `shutdownPpsOnThread()` retains `pps_active`/`pps_pumps_switching` and sets `PPS_FAULT_IO` if pump disable fails. | `test_fastchg`: `29/29` PASS |
| 4. BT UART TX | `package/bluetooth/EnumaBtBoard.h`, `EnumaBtDriver.cpp` | `enuma_bt_tx_handle_result()` retains HCI frame in `gWorkerTxBuf` on transient `uart6SendFifo()` failure with bounded retry (`ENUMA_BT_TX_MAX_RETRIES=5`) before explicit recovery drop. | `test_bt`: `7/7` PASS |
| 5. Wi-Fi / USB / SLPI / GMU | `package/wifi/EnumaAth11kStack.cpp`, `package/usb/Sm8250Dwc3.{h,c}`, `package/sensors/EnumaFastRpcCore.h`, `EnumaSlpiProbe.cpp`, `UniXNU-sm8250-common/kits/Sm8250Platform/A650GmuPower.c`, `A650Gmu.c` | `arenaInit()` publishes `gArena.va` (`__ATOMIC_RELEASE`) only after `gArena.blocks` & page-0 init succeed; `dwc3_ep_end_transfer()` returns status and USB reset increments `end_xfer_errors` on failure; FastRPC DMA split into 4×32 KiB slots with 5s timeout quarantine (`EnumaFrpcSlotPool`); `A650GpuRcgSet()` clears `ROOT_EN` on timeout; `A650Gmu.c` validates Q1 `q1_size`/`q1_rd`/`q1_wr` before draining. | `test_dwc3` PASS, `test_sensors` PASS, `test_camera` 7/7 PASS |

## 3. Verification Gates & Live Regression

- **Host C ASan+UBSan (`scripts/run_host_c_tests.sh`)**: `PASS=31 FAIL=0`
- **Python unit tests (`scripts/tests/`)**: `Ran 104 tests in 2.017s — OK (skipped=2)`
- **Build & static gates (`run-build.sh --verify`)**: `BUILD_ELAPSED_SEC=41`, `SIZE=182,534,144 B (174 MiB)`, `enuma-baseband=0`, `porting-record.py check` 14 areas OK, `bk check inputs --deny-history` `523 unique files, 0 failures`
- **Live regression (`enuma` / `COM4`, redacted)**:
  - `AUDIO st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0 mute=0 vol_q8=-512 apr_tx=11`, `AUDIO_OTP ok=8/8`, `AUDIO_HALO ok=8/8 fail=0x0 rc=0 en=1`
  - `WIFI st=3 err=0 nw_stg=4(lerr=0) sta=6 dma=COH_WB slab=7755/7755(f=0) txdrop=0`
  - `BT st=2 stg=10 err=0 tx=100 rx=236 drop=0`
  - `GPU st=10 pub=1 ok=46 err=0 rc=0`, `UFS err=0 sense=0x0`
  - `CAM_CAP st=7 pkts=1234 ecc=0 crc=0 fsr=0` & `CAM_REAR_CAP st=7 pkts=4232 ecc=0 crc=0 hdr=0x002b1400 nz=3072 fsr=0`
  - Sleep/wake cycle (`key power` off -> 4s -> `key power` on): clean resume, zero crash/hang
  - Battery: `m_soc=100%`, `m_t=29°C`, `chgr=0x47`, `fcc=0`, `m_ma=-206 mA` (charge terminated at 100%; parked cleanly in `fastboot`)
