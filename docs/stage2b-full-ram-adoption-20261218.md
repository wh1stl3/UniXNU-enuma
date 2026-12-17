# Stage 2b: Dynamic 6G/8G/12G Full RAM Adoption (2026-12-18)

## Scope & Architecture
- **Bootstrap safety invariant**: Keeps `configs/enuma_ufs_boot.toml` `owned_memory_size = "0xaa000000"` (2.66 GiB) strictly below the 4 KiB XNU bootstrap 6 GiB limit (`validate_enuma_adt_gate` `<= 0xB8000000`).
- **`DarwinBoot` pin**: Advanced isolated `enuma/.bk-cache/pinned-unixnu/drivers/DarwinBoot` to upstream `59fcf5d493a579d1a8a81b758a06686ff23f3910`, locked in `profiles/enuma/unixnu-pin.json` (`"drivers/DarwinBoot"`), and rebuilt `uefi-enuma` `SILICIUM_UEFI.fd` (`d30d7177...`).
- **ADT placeholder table**: Added `/chosen/darwinboot-memory-outside` (16 × 16-byte zeroed slots) and `/chosen/darwinboot-memory-outside-kept` (`0xB0000000:0x400000` ramoops guard) in `profiles/enuma/adt-arkv.toml`.
- **XNU 10063 outside-window adoption**: Added `profiles/enuma/enuma-window-outside-memory-adoption.patch` (derived from `Denis0x00-UniXNU-j716f` `@bb3e147` and `rui12366B-UniXNU-gts7xlwifi` `t970-memory-outside.patch`, BSD-2-Clause-Patent / APSL) + `profiles/enuma/outside-mem-objects.py` (9 objects: `pmap.o`, `pmap_data.o`, `pmap_cs.o`, `pmap_iommu.o`, `pmap_misc.o`, `pmap_ppl_interface.o`, `arm_vm_init.o`, `machine_routines.o`, `sleh.o`), wired into `link-support.py`, `merge-filelist.py`, `bootstrap-link.py`, `final-link.py` (`support=41`), and `profile.json`.
  - Automatically selects the larger contiguous DRAM side outside `[gPhysBase, gPhysBase + mem_size)` without straddling the main window or `< 0xB0400000` firmware/framebuffer (`0x9C000000`)/UEFI/RAMOOPS regions, supporting up to 10 GiB outside span (single image covers 6 GiB / 8 GiB / 12 GiB SKUs).
- **COM4 telemetry**: Added `mem` command in `package/usb/EnumaUsbCdc.cpp`.

## Hardware Verification (`d0fd0840`, Xiaomi Pad 5 Pro 5G 8 GiB, `slot=a`)
- Verified boot image: `out/current/bootimg-0.bin` (`4caf596f2800feb492b3f73751a0dc6afc195b8ce90225de3f55c65995be8be4`, 182,364 KiB).
- Safety protocol: First verified via temporary `fastboot -s d0fd0840 boot`, then flashed permanently to `boot_a`.
- **COM4 `mem`**:
  - `MEM max_mem=7166 MiB sane_size=6996 MiB outside=[0x16a200000..0x280000000) (4446 MiB)` (**7.00 GiB total / 6.83 GiB sane_size**, dynamically adopting **4,446 MiB = 4.34 GiB** above the 2.66 GiB bootstrap window).
- **Display & Lockscreen**:
  - `DPU_DIRECT flips=41 map=3 mfail=0 slow=0 maxus=8449` (`8.45 ms`, 120 Hz); lockscreen visually verified via webcam (`3:35`).
- **Full-Stack Regression**:
  - `GPU st=10 pub=1 lvl=1 busy=0 ok=44 err=0 rc=0`
  - `AUDIO st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0`, `AUDIO_UC open=1 clk=1`, `amps_pwr=0 io_act=0`
  - `WIFI st=8 rc=0 mst=2 rdy=1`, `WIFI_BSS cnt=8`
  - `BB st=7`
  - `UFS hci=0x300 hw=0x40020000 fua=2182 s35=0/0 sense=0x0`
  - `CPU=300/710/844 L3=300`, `BATT icl=1500 rb=1500`
  - `PWRCTL ready=1 pon_apid=13 pe_hook=1`, `PSCI ready=1`
  - Clean `reboot-fastboot` back to `d0fd0840 fastboot`.
- **Host Gates**:
  - `scripts/test_enuma_adt_gate.py`: 9/9 PASS
  - `scripts/tests/test_enuma_arkv_package.py`: 13/13 PASS
  - `UniXNU/scripts/porting-record.py check`: 88 structured areas PASS
- **Note**: Full page-by-page adoption (`1.14M` 4 KiB pages) adds ~95s to early boot; a follow-up wave can batch `vm_page_create()` per 2 MiB chunk and probe per 64 KiB once WSL `/usr/bin/perl` digest (`PERL_SHA256`) is refreshed in a clean rebuild.
