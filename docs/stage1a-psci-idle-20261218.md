# Stage 1a Verification Record: SM8250-AC PSCI Idle Core Power-Down (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Flashed Image**: `out/current/bootimg-0.bin` SHA-256 `47b95c01631d38902e5bfdbfc31c4b2e7d9ae780fa72b1ab5239ac0350926eb2`
- **Verification Status**: `self-checked` (on-device COM4 PSCI telemetry + 10× swipe FPS verification).

## 1. Root Cause & Changes Implemented

- Initial check with `armcpu-psci-idle=1` showed `ready=1` but `att=0` because `enuma`'s `osfmk/arm64/cpu.c` had not yet wired `arm64_platform_idle_enter_hook` / `arm64_platform_idle_resume_hook` (only weak `nullptr` placeholders existed in `arm-drivers.py`).
- Added single-file XNU override `profiles/enuma/arm64-cpu-object.py` (reusing `UniXNU-sheng/patches/xnu-12377/sheng-psci-idle.patch` + `Denis0x00-UniXNU-j716f/patches/xnu/j716f-platform-sleep.patch` adapted to `xnu-10063`), wired into `link-support.py`, `merge-filelist.py`, `bootstrap-link.py`, `final-link.py`, and `profile.json`.
- Enabled `armcpu-psci-idle=1` in `profiles/enuma/package.py` `KERNEL_ARGS`.
- Added `COM4 psci [0..4]` diagnostic & runtime mode-switch command in `package/usb/EnumaUsbCdc.cpp` calling `armcpu_stats_row(0..1)` and `armcpu_psci_idle_control`.

## 2. Hardware Verification Evidence (`d0fd0840`)

- **PSCI Firmware Support**: `psci version=10001 suspend=3 mode=0`, `ready=1`, `entry=0xc7ce4000`.
- **`armcpu-psci-idle=1` (panel-off default)**:
  - Lockscreen reached (`flips=47`), 10× Home Screen swipe: **`Avg 85.9 FPS (11.64 ms) / P50 10.82 ms / P95 17.22 ms / 1% Low 44.3 FPS / jank33=0 / slow=0 / coh=0xf`**.
  - Early boot panel-off transitions already exercised `att=3 pd=3 err=0 last=0`.
- **`armcpu-psci-idle=2` (bright-screen adaptive idle runtime test)**:
  - 15 s idle soak + 10× swipe: **`att=1194 pd=1190 inl=0 err=0 last=0 mig=0 skt=0 sks=202 gicr=0 | pd_cpu=0/0/0/0/598/592/0/0 | dbg wake=0 to=0 skip=0`**.
  - 10× swipe FPS under active PSCI power-collapse: **`Avg 86.0 FPS (11.62 ms) / P50 10.75 ms / P95 16.35 ms / jank16=11 / jank33=1 / slow=0 / coh=0xf`** — zero regression and zero wake hangs.
- **Full-Stack Regression**: `UFS hci=0x300 fua=4275 sense=0x0`, `GPU ok=56 err=0 rc=0`, `BATT icl=1500 rb=1500 m_soc=99%`, clean `reboot-fastboot`.
