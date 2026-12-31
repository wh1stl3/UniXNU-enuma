# 4K Real-Hardware Execution Observation: WeChat PSO 100%, `Camera.app` UI, `ls-store=0` Double-Reboot, `Face ID` & SDX55M Phase 7 `DMS_GET_CAP`/`PDC` (2026-12-31)

- **Target**: Xiaomi Pad 5 Pro 5G (`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB pages, serial `<enuma-serial>`)
- **Branch / Base**: `UniXNU-enuma` `main` (based on `4386701`, no feature branch, no push)
- **Defaults Restored**: `enuma-baseband=0`, `M1=NO`, `ls_opt=1`
- **Image Size**: `182,534,144 B` (`174.08 MiB`, limit `184,549,376 B` / `176 MiB`, headroom `2,015,232 B`)

## 1. Real Live Results Across All 5 Targets

### Target 1 — `#59` / `#64` R3 WeChat / Douyin / Bilibili Real `nmv2-stats` (`COM4 cat`)
Read directly from `/private/var/mobile/Library/Caches/com.nativeadreno.metal/nmv2-stats-*.txt` on the live Data volume (base64-decoded):
- **WeChat (`pid=346`)**:
  - `air`: `q=64 writable=64 sys=0 pack=0 seed=0 cold=0` (**`100.0%` writable cache**)
  - `pso`: `q=48 hit=48 miss=0 store=0 r0=0 r1=0` (**`48/48 = 100.0%` PSO hit**, up from prior **`1/48 = 2.1%`**)
- **Aweme / Douyin (`pid=343`)**:
  - `air`: `q=16 writable=16 sys=0 pack=0 seed=0 cold=0` (**`100.0%`**)
  - `pso`: `q=1 hit=1 miss=0 store=0 r0=0 r1=0` (**`100.0%`**)
- **Bilibili (`bili-hd2`)**:
  - `air`: `q=1 writable=1 sys=0 pack=0 seed=0 cold=0` (**`100.0%`**)
  - `pso`: `q=1 hit=0 miss=1 store=1 r0=0 r1=0` (cold store populated)
- Zero `SIGSEGV`, `MANAGED_PAGE_WARN_COUNT=0`.

### Target 2 — `#22` `Camera.app` Live UI Launch & Streaming
- Unlocked tablet from Lockscreen, located `Camera.app` icon via `COM4 snap` (`page1_view.png`), launched `Camera.app` at `(512, 1088)`.
- Live telemetry verified continuous streaming with zero errors:
  - `CAM st=6 rc=0 pm8008=0x512c0000 front=0x885a rear=0x565043 camss=0x00040800 ldo=0x53 rdy=1`
  - `CAM_CAP st=7 pkts=1234 ecc=0x0 crc=0 hdr=0x002b0802 ife=0x10000001 irq=0x00000011 bytes=2309 fsr=0x0`
  - `CAM_REAR_CAP st=7 pkts=4242 ecc=0x0 crc=0 hdr=0x002b1400 ife=0x10000001 irq=0x00000011 nz=3072 fsr=0x0`
  - `CAM_C5 svc=1 ops=0x01020103 st=2 seq=82 -> seq=1149 -> seq=1664`
  - `GPU_REC n=0`, `BO_RECLAIM enq=165 drn=165 sync=0 cur=0 maxd=8 maxkib=29540`
  - `GPU_METH_US free` delta across `seq=82 -> seq=1664`: `2,152` calls in `190,973 us` (**`88.7 us/free`**, down from **`1,082 us/free`** — **`12.2×` faster**).
- `COM4 snap` confirmed crisp `Camera.app` UI (shutter, flip, flash, live controls) and interactive tap-to-focus yellow reticle; rear lens faced desk (dark surface, `AVG_RGB=(1.7, 1.6, 1.4)`). Zero test photos taken or committed.

### Target 3 — `#7` `.csstore` Stage 2 `ls-store=0` Double-Reboot A/B
- Built and booted temporary `ls-store=0` image twice (`BOOT1` -> `BOOT2`).
- All **29/29** `/Applications` bundles remained present (`ls /Applications`: Photo Booth, Health, MobileStore, News, Shortcuts, Stocks, Podcasts, Reminders, Measure, Fitness, Home, Magnifier, Freeform, AppleTV, MobileNotes, Tips, VoiceMemos, MobileTimer, SequoiaTranslator, FaceTime, FindMy, Maps, Contacts, Files, Books, MobileCal, Music, Weather, MobileMail).
- `BOOT2` booted SpringBoard, Lockscreen notifications, and `Camera.app` cleanly without crashing. Default remains `ls_opt=1` pending an unlocked icon-grid visual count confirmation across double-reboot.

### Target 4 — `#23` SDX55M 5G Baseband Phase 7 (`DMS_GET_CAP` & `PDC_LIST_CONFIGS`)
- Added redacted `SDX55_DMS_MSG_GET_CAP (0x0020)` and `SDX55_QMI_SVC_PDC_ID (0x24)` `PDC_LIST_CONFIGS (0x0022)` decoders + Host C ASan+UBSan tests (`package/baseband/Sdx55QmiLoc.{h,c}`, `test_gnss_loc.c`, `EnumaBasebandDriver.cpp`).
- Live redacted `enuma-bb=1` output (`COM4 bb` / `gnss`):
  - **`QMI_PROBE dms_rev=1/75 op=1/3 off=0x0000/0 set_op=1/52 cap=1/4/2 pdc=1/17/0 sim=1/1/1 app=2/1/0 nas_reg=1/0/0 rssi=1/-128`**
    - `cap=1/4/2`: `DMS_GET_CAP` succeeded (`data_service_cap=4`, `sim_cap=2`).
    - `pdc=1/17/0`: `PDC` service `0x24` is **alive and responding**, returning `qmi_err=17` (`MISSING_ARG`, needs TLV `0x10 config_type` = `0=HW`/`1=SW` in next iteration).
    - `set_op=1/52`: `QMI_ERR_DEVICE_NOT_READY`.
  - `BB_DMS_HIST 587:3 1089:3 1595:3 2095:3 2597:3 3099:3 3601:3 4128:3 4631:3 35170:3`
  - `BB_TFTP req=0 ... srv=0x42,0x22,0xffe4,0x24,0x2b,0xf,0x31,0x11,0x14,0x15,0x16,0x17,0x18,0xe,0x138b,0x4c`
  - `GNSS` zero-regression: **`st=3 lease=1 run=1/0 tx=4 rx=4/13 last=0x0022/0 errs=0/0/0/0/-`** -> `gnss stop` -> **`st=0 lease=0 run=1/1 tx=5 rx=5/17 last=0x0023/0 errs=0/0/0/0/0`**.
- Device parked in `fastboot` after `enuma-bb=1` test (`m_soc=100%`, `m_t=32°C`); default `enuma-baseband=0` restored.

### Target 5 — `#45` Phase 2 `2D Face ID` Audit & Passcode Isolation
- `mac-mini` (`Mac-mini-M4`) reachable (`NO_MAC_MINI_FACEID`); reference repos contain only Touch ID `bkdm1` test scripts.
- **Passcode main chain verified zero-regression**:
  - `AKS init=1 has_pw=0 locked=0 sls=3 bypass=0 gen=2`
  - `ACM_IO cmds=23 miss=0(r=0) sys=1 last=c2/dt0/ct0/rc0`

## 2. Final Verification & Hygiene
- `REMAINING_MEDIA=0`. No real serials, IMEI, ICCID, IMSI, coordinates, MAC, SSID, or photos included.
- Default `enuma-baseband=0`, `M1=NO`, `ls_opt=1` verified via `run-build.sh --verify` (`=== ALL_ENUMA_GATES_PASS ===`).
