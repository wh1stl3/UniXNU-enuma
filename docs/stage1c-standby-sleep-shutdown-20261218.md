# Stage 1c Verification Record: True Display-Off Standby, Sleep Wake Source & PM8150 True Shutdown (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Verified Image**: `out/current/bootimg-0.bin` SHA-256 `265355c01d4d55742962e98aed8ca073830ed79a26bb79299a9219a5f1c656be`
- **Verification Status**: `self-checked` (on-device COM4 `pwr` / `standby` / `psci` / `batt` / `fps` telemetry; power-button wake & true shutdown queued for 5-minute manual checklist).

## 1. Changes Implemented

1. **True Display-Off Standby (`package/display/EnumaDpuSmmu.cpp` + `package/power/EnumaBacklight.cpp`)**:
   - Implemented strong `sheng_display_standby_notify(bool standby)` overriding weak stub: sets `native_legacy_panel_off`, disarms/re-arms DPU hardware VBlank IRQ (`sheng_dpu_vblank_arm`), and sends MIPI DCS `0x28+0x10` / `0x11+0x29` on dual-DSI v2.4 (`DSI0@0x0AE94000`, `DSI1@0x0AE96000`) via TPG DMA FIFO (ref: `Denis0x00-UniXNU-j716f/package/display/J716fBacklightDsi.h`, BSD-2-Clause-Patent).
   - Wired `EnumaBacklight::stepFade()` zero/non-zero transitions to invoke `sheng_display_standby_notify()`.
2. **PM8150 True Shutdown / Reboot & SM8250 Sleep Wake Source (`package/power/EnumaPowerControl.cpp`)**:
   - Reused `J716fPowerControlCore.h` + `J716fSleepCore.h` (`bb3e147`, BSD-2-Clause-Patent) and `pdx203` `zzzzzzzzzm-halt-board.patch` (`3983e71`) patterns.
   - Maps SM8250 SPMI v5 PON (PPID `0x008`, APID `13`), `IMEM_RESTART_REASON (0x146BF65C)`, `MPM_PS_HOLD (0x0C264000)`, and `PDC (0x0B220000)` in a 4 s deferred worker thread.
   - Hooks `PE_halt_restart` for true PM8150 `PON_PS_HOLD_RST_CTL = 0x04 (SHUTDOWN)` + PSCI `SYSTEM_OFF` + `MPM_PS_HOLD` fallback (preserving `enuma_panic_fastboot_reboot` on panics).
   - Registers PM8150 `KPDPWR_N` wake source (PDC pin 1 / GIC SPI 481 = INTID 513) with `armcpu_sleep_register()` for `platform-sleep=1`.
3. **SM8250 UFS HCI 3.0 AH8 Evaluation**:
   - Audited `NativeUfs.cpp` (`gRootDiagnostic.ahit = read32(gHost.hc, 0x18)`). Under SM8250 HCI 3.0 (`0x300`) D5/D9 gate, `AHIT` is left at firmware default to avoid UFS link-hibern8 regressions on persistent root (`sense=0x0`).
4. **COM4 Diagnostics (`package/usb/EnumaUsbCdc.cpp`)**:
   - Added `pwr` and `standby <0|1>` commands.

## 2. Hardware Verification Evidence (`d0fd0840`)

- **Power Control & Wake Source**:
  - `PWRCTL ready=1 pon_apid=13 psci_off=1 psci_rst=1 sleep_reg=0 pdc=0x20000 pe_hook=1 wake=0` (`sleep_reg=0` expected while `platform-sleep=1` is opt-in).
- **DSI v2.4 & Standby Soak**:
  - Detected dual-DSI v2.4 hardware: `dsi0_ver=0x20040000 dsi0_ctrl=0x77 dsi1_ctrl=0x77`.
  - During 12 s `standby 1` soak: `armcpu-psci-idle=1` automatically triggered secondary core power-collapse (`att=3 -> 12, pd=3 -> 12, err=0, last=0`).
  - Battery telemetry (plugged into 1500 mA BC 1.2 Hub at 99% CV taper): bright idle `m_ma=287 mA` vs standby `m_ma=285 mA` (unplugged delta queued for manual test).
  - *Follow-up fix applied in commit*: Reordered `VIDEO_MODE_EN` pause before LP DCS short writes so video-mode DSI (`0x77`) completes TPG DMA FIFO without timeout (`dsi_rc=0`), to be confirmed on Stage 2a boot.
- **Full-Stack Zero Regression**: `CPU=300/710/844 L3=300 | GPU lvl=1 ok=43 err=0 rc=0 coh=0xf`, `UFS hci=0x300 fua=3026 sense=0x0`, `BACK_IN_FASTBOOT=true`.
