# 4K Consolidation Observation: `klog` Flood Fix, `bindfs`/`csstore`, Camera, `2D Face ID` Audit & SDX55M Phase 7 (2026-12-31)

- **Target**: Xiaomi Pad 5 Pro 5G (`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB pages, serial `<enuma-serial>`)
- **Branch / Base**: `UniXNU-enuma` `main` (based on `8622ae4`, no feature branch, no push)
- **Defaults Preserved**: `enuma-baseband=0`, `M1=NO`, `ls_opt=1`
- **Image Size**: `182,534,144 B` (`174.08 MiB`, limit `184,549,376 B` / `176 MiB`, headroom `2,015,232 B`)

## 1. Stage-by-Stage Results

### Stage 1 — `#59` Silence `IOMemoryDescriptor` `klog` Flood
- Rate-limited `OSReportWithBacktrace("IOMemoryDescriptor physical with managed page ...")` in `profiles/enuma/io-memory-descriptor-object.py` to the first 4 occurrences using an atomic counter (`s_enuma_managed_page_warns`).
- **Live verification (`COM4 klog`)**: `MANAGED_PAGE_WARN_COUNT=0` — 16 KiB `klog` ring is completely clear of `IOMemoryDescriptor` spam.
- **Open note**: WeChat Cold Start `nmv2-stats` was still not emitted into the kernel `klog` ring (it logs via userland `os_log`/`stderr`); exact Cold Start #2 `pso`/`air` hit rates remain to be collected via userland `log stream`.

### Stage 2 — `#7` `.csstore` Stage 2 (`/Applications` `bindfs` Identity Verification)
- `profiles/enuma/bind-vfsops-object.py`: kept `lowervp` referenced across `vnode_lookupat()` in `bindfs_vget()` and added `BINDVPTOLOWERVP(*vpp) != lowervp` identity check before `vnode_put(lowervp)`.
- `profiles/enuma/vfs-syscalls-object.py`: extended `native_reported_fsid()` to also normalize `/Applications` union/stacked mounts for non-`coreservicesd` callers while keeping `coreservicesd` exempt (avoiding `FileIDTree` `SIGABRT`).
- Added unit tests in `scripts/tests/test_enuma_bindfs_csstore.py` (registered in `.github/workflows/ci.yml`).
- Default remains `ls_opt=1` pending a dedicated double-reboot `ls_opt=0` 29-app survival A/B.

### Stage 3 — `#22` Camera Front/Rear & Passcode Isolation
- `COM4 cam` telemetry in default boot before UI capture: `CAM st=0` / `CAM_CAP st=0` / `CAM_REAR_CAP st=0` (lazy on-demand init, zero errors). Interactive `Camera.app` UI front/rear live preview verification remains queued for manual/visual session. No test photos created or committed.

### Stage 4 — `#45` Phase 2 `2D Face ID` Audit & Passcode Zero-Regression
- `mac-mini` (`Mac-mini-M4`) is reachable from WSL root SSH (`NO_MAC_MINI_FACEID` — no prebuilt `libBKDM2.dylib` or `biometrickitd.pearl` artifacts staged).
- Local reference repo search found only Touch ID `bkdm1` test helpers (`test-bkdm1-*.py` in `iola1999-hackios-redmi-k90-annibale`), not Pearl 2D Face ID `libBKDM2.dylib`.
- **Passcode main chain verified zero-regression (`COM4 aks`)**:
  - `AKS init=1 has_pw=0 locked=0 sls=3 bypass=0 gen=2`
  - `ACM_IO cmds=1 miss=0(r=0) sys=1`

### Stage 5 — `#23` SDX55M 5G Baseband Phase 7 (`enuma-bb=1` single-boot probe, restored to `enuma-baseband=0`)
- Added `g_qrtr_srv_svcs[16]` discovery logging (`srv=...` in `BB_TFTP`) in `package/baseband/EnumaBasebandDriver.cpp`.
- Confirmed `Sdx55QmiLoc.c` & `test_gnss_loc.c` already decode & test `DMS` TLV `0x01`/`0x10`/`0x11` (`hw_restricted`).
- **Live redacted `enuma-bb=1` results (`COM4 bb` / `gnss`)**:
  - `BB st=8 rc=0 simg=12 ch=0x000001ff bar0_bad=0 st=0x201`
  - `BB_DMS_HIST 556:3 1069:3 1577:3 2087:3 2598:3 3110:3 3620:3 4148:3 4658:3` (boots straight into `op=3 OFFLINE`).
  - `QMI_PROBE dms_rev=1/75 op=1/3 off=0x0000/0 set_op=0/0 sim=1/1/1 app=2/1/0 nas_reg=1/0/0 rssi=1/-128` (`hw_restricted=0`, `offline_reason=0x0000`).
  - `BB_TFTP req=0 r=0 w=0 miss=0 ref=0 blk=0 err=0 srv=0x42,0x22,0xffe4,0x24,0x2b,0xf,0x31,0x11,0x14,0x15,0x16,0x17,0x18,0xe,0x138b,0x4c` (`PDC=0x24` and `SERVREG_NOTIF=0x42` announced; `SERVREG_LOC=0x40` not in first 16).
  - `GNSS` zero-regression: `st=3 lease=1 run=1/0 tx=4 rx=4/15 last=0x0022/0 ind=0x0024 errs=0/0/0/0/-` -> `gnss stop` -> `st=0 lease=0 run=1/1 tx=5 rx=5/19 last=0x0023/0 ind=0x0024 errs=0/0/0/0/0`.
  - Device parked in `fastboot` after `enuma-bb=1` test showed `m_ma=-113 mA` (`m_soc=100%`, `m_t=31°C`); default `enuma-baseband=0` immediately restored.

## 2. Final Default-State Verification
- `enuma-baseband=0` restored in `profiles/enuma/boot_args.json` and rebuilt via `run-build.sh --verify` (results appended/confirmed in commit check).
- `REMAINING_MEDIA=0`. No real serials, IMEI, ICCID, IMSI, coordinates, MAC, SSID, or photos included.
