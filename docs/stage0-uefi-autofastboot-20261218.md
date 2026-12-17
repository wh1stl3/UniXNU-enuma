# Stage 0 Verification Record: UEFI / DarwinBoot Auto-Fastboot Fallback (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Firmware FD**: `SILICIUM_UEFI.fd` SHA-256 `6330b8ed3af1a1d6239687001121caa19f765ee9563ca3fb2a9c5119e34726c4` (`3,145,728` bytes)
- **Flashed Production Image**: `out/current/bootimg-0.bin` SHA-256 `5908578af64a079362d47a5c2d9fe8c930e750a0ccef70ca30da574dbdb2f34a` (written to `boot_a` after temporary `fastboot boot` verification)
- **Verification Status**: `self-checked` (hardware-tested via temporary `fastboot boot` for both normal lockscreen boot and deliberate UEFI synchronous Data Abort recovery).

## 1. Changes Implemented

1. **`enumaPkg/Library/EnumaResetSystemLib`**:
   - Replaces `ArmPsciResetSystemLib` for `ResetSystemLib` and `HwResetSystemLib` in `enuma.dsc`.
   - Routes `ResetPlatformSpecific(..., L"bootloader")` and `ResetSystem(EfiResetCold, EFI_TIMEOUT, ...)` (WatchdogTimerDxe timeout) through PM8150 SPMI PON warm-reset (`SOFT_RB_SPARE = PON_REASON_BOOTLOADER`, `PON_PS_HOLD_RST_CTL = PON_WARM_RESET`), `IMEM_RESTART_REASON (0x146BF65C) = 0x77665500`, `SCM_WDOG_DEBUG_OFF`, `SCM_HALT_PMIC_ARB`, `PS_HOLD (0x0C264000) = 0`, with PSCI `SYSTEM_RESET` fallback.
2. **Unhandled UEFI Synchronous Exceptions (`Resources/MuPatches/CpuException-Fastboot.patch`)**:
   - Applied during EDK2 build via `configs/enuma_ufs_boot.toml` `[firmware] patches`.
   - Replaces `ASSERT(FALSE); CpuDeadLoop();` and recursive-exception `CpuDeadLoop();` in `UefiCpuPkg/Library/CpuExceptionHandlerLib/AArch64/CpuExceptionHandlerLib.c` with ramoops/serial flush + `ResetPlatformSpecific(sizeof(L"bootloader"), L"bootloader")`.
3. **DarwinBoot / UniXNU / BDS Failure Fallback & Early Watchdog**:
   - `RamoopsLogLib.c`: `RamLogWrite` also catches `DARWINBOOT: boot refused:` and `UNIXNU: menu: entry ... returned <non-Success>` to auto-reboot into fastboot instead of stalling in the UEFI menu.
   - `BootManager.c`: `PlatformBootManagerUnableToBoot()` stalls 3 s and calls `gRT->ResetSystem(EfiResetPlatformSpecific, EFI_NOT_FOUND, sizeof(L"bootloader"), L"bootloader")` instead of `EfiResetShutdown`.
   - `PlatformBootManager.c`: `DeviceBootManagerBdsEntry()` arms a 90 s UEFI watchdog (`gBS->SetWatchdogTimer(90, 0x10000, ..., L"bootloader")`, cleared by `UniXNURun()` once boot UI starts) to catch silent pre-menu hangs without risking XNU runtime resets.

## 2. Hardware Verification Evidence (`d0fd0840`)

1. **Step 0A — Temporary `fastboot boot` of production `bootimg-0.bin` (`5908578a...`)**:
   - `COM4` online at `t=24.5s`; reached lockscreen `flips=42` (`P50 8.33 ms`, `slow=0`, `coh=0xf`, `UFS hci=0x300 fua=3010 sense=0x0`, `BATT icl=1500 rb=1500`).
   - Returned cleanly to `d0fd0840 fastboot` via `COM4 reboot-fastboot`.
2. **Step 0B — Temporary `fastboot boot` of simulated UEFI synchronous Data Abort (`ENUMA_TEST_UEFI_EXCEPTION` -> `*(volatile UINT64 *)0xDEAD0000ULL`)**:
   - `EXC_AUTO_FASTBOOT_RECOVERED=true elapsed=16.93s`; `fastboot -s d0fd0840 getvar product` confirmed `product: enuma` with zero manual button presses.
3. **Step 0C — Permanent `boot_a` flash**:
   - Flashed verified `5908578a...` to `boot_a` (`5.585s`), parked in `fastboot`.
