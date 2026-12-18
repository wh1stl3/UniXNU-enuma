# Stage 2 Verification Record: Portrait 800pt Keyboard Fix & Dynamic ROM Capacity (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Verified Image**: `out/current/bootimg-0.bin` SHA-256 `0597560f199b3efb5e5f6e7bd0e6a53c0708296388d315b0258e6e85f859f801` (verified via temporary `fastboot boot` Boot #1, then flashed to `boot_a` and verified via Boot #2 directly from `boot_a`)
- **Verification Status**: `self-checked` (host unit tests 3/3 + ADT 9/9 + memory 4/4 + `porting.toml` 88/88 + dual-boot on-device verification; portrait keyboard typing feel queued for 5-minute manual checklist).

## 1. Changes Implemented

1. **Portrait 800 pt Keyboard Width Fix (`UIKBScreenTraits` `text-fixup`)**:
   - **Root Cause (`21H461` `UIKitCore` in `dyld_shared_cache_arm64.03`)**:
     - Disassembled `UIKBScreenTraits` idiom lookup at `0x18a1a1160..0x18a1a1340` (`0x18a1a11c4`: `mov w9, #6`, looping over 6 iPad size entries at `0x18b33efa0`: `(768,1024)`, `(810,1080)`, `(834,1112)`, `(820,1180)`, `(834,1194)`, `(954,1366)`).
     - The loop matches by `w + h <= screen_w + screen_h`: for `enuma` (`800 × 1280 pt`, `w + h = 2080`), it matched Entry 4 (`834 + 1194 = 2028 <= 2080`) and selected the **834 pt** 11" iPad Pro keyboard idiom despite `enuma` being `800 pt` wide, causing the exact `(834 - 800) / 2 = 17 pt = 34 px` right-edge clipping and `.?123` relayout revert.
   - **Fix (`profiles/enuma/package.py`)**:
     - Added minimal 4-byte `UIKB_TRAITS_800PT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,33f51c4,c9008052,29008052"` (`mov w9, #6` -> `mov w9, #1`), restricting the lookup to Entry 0 (`768 × 1024`, `768 <= 800 pt`) while keeping `artwork-device-subtype=2732` completely untouched.
2. **Dynamic ROM / `userdata` Capacity Adaptation (`128G / 256G / 512G / 1T`)**:
   - Audited `configs/enuma_ufs_boot.toml`, `profiles/enuma/`, `candidates/enuma-data-store-20261201/`, and `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp`:
     - Confirmed zero hardcoded 256 GiB partition sizes, LBA offsets, or GPT CRCs.
     - `NativeUfs.cpp` dynamically probes LUN 0 GPT `"userdata"` (`first`, `last <= 0xffffffff`, supporting up to 16 TiB in 4 KiB blocks) and places the persistent `SHNGDATA` overlay at `last + 1 - reserve - blocks` with a 4 MiB guard past `SHNGROOT`.
   - Added `scripts/tests/test_enuma_stage2_gates.py` verifying `UIKB_TRAITS_800PT_TEXT_FIXUP` opcode encoding, `artwork-device-subtype=2732` preservation, dynamic `128G / 256G / 512G / 1TB` GPT boundary placement, too-small (`10G`) overlap refusal, and absence of hardcoded 256G constants.

## 2. Verification Evidence

- **Host Gates**: `test_enuma_stage2_gates.py` **3/3 PASS**, `test_enuma_memory_adoption.py` **4/4 PASS**, `test_enuma_adt_gate.py` **9/9 PASS**, `porting-record.py check` **88/88 PASS**.
- **On-Device Dual-Boot Persistence (`d0fd0840`)**:
  - **Boot #1 (temporary `fastboot boot`)**: `COM4_OPEN elapsed=36.9s`, `LOCKSCREEN_READY flips=4->5` (zero UIKitCore/SpringBoard crash), `MEM max_mem=7166 MiB sane_size=6994 MiB`, `UFS hci=0x300 fua=996 sense=0x0`, `PSCI cur_mode=2`, `GPU_REC n=0`, `AUDIO amps=8/8 amps_pwr=0`, `BB st=0`, `WIFI_SCAN_NOW bss=7`.
  - **Boot #2 (flashed `boot_a`, `fastboot reboot`)**: `COM4_OPEN elapsed=32.3s`, `LOCKSCREEN_READY flips=37 at 203.7s`, **`P50=8.33 ms / P95=15.83 ms` (true 120 Hz)**, `MEM max_mem=7166 MiB`, `UFS hci=0x300 fua=3017 s35=0/0 sense=0x0`, `PSCI cur_mode=2 att=38 pd=36 err=0`, `STANDBY enter=1 exit=1 dsi_rc=0 en=1`, `WIFI_SCAN_NOW bss=12`, `BATT icl=1500 rb=1500`, `T=30/28/23 °C`.
- **Stage 3 (Optional) Note**: Option A (live video-mode DSI VFP porch 120→60 Hz) and Option B (`ShengUfs` multi-slot `readv` inside SHA-pinned `NativeUfs.cpp`) are deferred cleanly to preserve the verified D5/D9 HCI 3.0 UFS and 120 Hz HS-mode display stability.
