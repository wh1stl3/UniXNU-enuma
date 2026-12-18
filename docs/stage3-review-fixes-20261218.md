# Stage 3 Review Sign-Off Fixes & Full-Lockscreen Regression (2026-12-18)

Addresses the 3 review conditions against `UniXNU-enuma@6563846` + `uefi-enuma@0c30a52`:

## 1. P1 — Hard Exclusion of `0xB8000000..0xBC000000` (64 MiB `ath11k` DMA Arena)
- `profiles/enuma/adt-arkv.toml`: appended `(0xB8000000, 0x04000000)` to `/chosen/darwinboot-memory-outside-kept` alongside ramoops `(0xB0000000, 0x00400000)` (32 bytes total).
- `profiles/enuma/enuma-window-outside-memory-adoption.patch`: added in-kernel defense-in-depth exclusion for `0xB8000000..0xBC000000` in `arm_vm_outside_add()` at the same level as ramoops.
- `scripts/tests/test_enuma_memory_adoption.py`: added `test_low_side_excludes_ath11k_dma_arena()` forcing low-side selection (zero high RAM above main window) with both empty and populated `kept` tables, asserting `[(0xB0400000, 0xB8000000), (0xBC000000, 0xC0000000)]` with zero overlap against `0xB8000000..0xBC000000` and `0xB0000000..0xB0400000`.
- Host gates: `test_enuma_memory_adoption.py` 4/4 PASS, `test_enuma_adt_gate.py` 9/9 PASS, `test_enuma_arkv_package.py` 13/13 PASS, `UniXNU/scripts/porting-record.py check` 88/88 PASS.

## 2. P1 — Full Lockscreen (`flips >= 15`), 10× Swipe Benchmark & `memory-outside=0` Fallback (`d0fd0840`)
- Verified boot image: `out/current/bootimg-0.bin` (`834774d0178a5ca09fd4a840d6ca2def27b799ccc8272f3b43b6049ebe5dee4c`, 182,364 KiB), verified via temporary `fastboot boot` then flashed permanently to `boot_a`.
- **Full-Stack Telemetry (with 113 `ath11k` objs + MSI SPI 141 + `unixnu-wpa_supplicant 2.12` + 7 GiB RAM)**:
  - `COM4_OPEN elapsed=22..25s`, `MEM max_mem=7166 MiB sane_size=6994 MiB outside=[0x16a200000..0x280000000) (4446 MiB)`
  - `COM4 wifi-scan`: `WIFI_SCAN_NOW bss=8` (dual-band 2.4 GHz + 5 GHz WPA2/WPA/2 APs)
  - `WCN_WIFI_STACK`: `st=3 err=0 nw_stg=4(lerr=0) sta=1 msi=910(att=1,rc=0,bits=0x000000fd) dma=42558K/42558K(fail=0) scans=1 bss=8 ch=102 en0=1 ctl=sess:1/conn:1/disc:0 acc=19 disp=19`
  - `AUDIO`: `st=5 amps=8/8 lpass=5 AUDIO_UC open=1 sio=1 stop=1 wr=885 fr=169920 clk=1` (unlock chime played via Q6ASM + 8×CS35L41 and auto-powered back down to `amps_pwr=0 io_act=0`)
  - `BB`: `st=7` (deferred post-`flips>=15` bring-up completed)
  - `UFS`: `hci=0x300 hw=0x40020000 fua=2135 s35=0/0 sense=0x0`
  - `PSCI`: `ready=1`, `PWRCTL`: `ready=1 pon_apid=13 pe_hook=1`, `CPU=300/710/844 L3=300` (idle OPP drop verified)
- **Full Lockscreen (`flips=46 -> 389`) 10× Mechanical Swipe Benchmark (`diag_level=2`, `-v serial=3`)**:
  - `FRAMETIME n=256 avg=79.9fps(12.50ms) low1=39.0fps(25.59ms) low01=37.4fps(26.71ms)`
  - `FRAMETIME_P p50=11.82ms p95=18.63ms p99=21.06ms jank8/16/33=247/34/0 idle=2`
  - `DPU_DIRECT flips=389 slow=0 maxus=8360 fb=0`, `GPU_REC n=0`, `GPU_LF calls=40 hits=40`, `GPU_METH sub5=0 sub19=411 stat8=4`
- **`memory-outside=0` One-Click Fallback (temporary `fastboot boot` only, not flashed)**:
  - `FALLBACK_COM4_OPEN elapsed=36s`, `MEM max_mem=2720 MiB sane_size=2548 MiB outside=[0x0..0x0) (0 MiB)`, `GPU st=10 ok=3 err=0`, `UFS fua=6 sense=0x0`, clean `reboot-fastboot`.

## 3. P2 — `enuma/AGENTS.md` Cleanup
- Replaced stale 2026-12-13/16 "下一步 / 阻塞" sections in `enuma/AGENTS.md` with the current 2026-12-18 Stage 0–3 status and manual verification queue (left `.gitignore`-d `profiles/enuma/tree/` untouched for manual cleanup).
