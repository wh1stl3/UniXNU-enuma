# Stage 3: Full Linux v7.0.14 `ath11k` + `mac80211/cfg80211` + Signed `wpa_supplicant 2.12` (2026-12-18)

## Scope & Provenance
- **Upstream sources (isolated in `enuma/.bk-cache/ath11k-work`, zero cross-use of `nuwa`)**:
  - `UniXNU/Ath12kWifi@a1f973758545c7d0adbe77067f2f0686d258fcef` (BSD-2-Clause-Patent)
  - Linux `v7.0.14` (`458c6079fc1d41d564c37679c8ace02cd83ee817`, GPL-2.0 / dual BSD)
  - FreeBSD `releng/15.1` (`95719d8a895bf8170851e9844d9b4092b1d2b6fe`, BSD-2-Clause)
  - `wpa_supplicant-2.12` (`08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6`, BSD-3-Clause)
- **Board adapter provenance**: Ported from `Denis0x00-UniXNU-j716f@bb3e147` (`scripts/build-j716f-ath11k-wifi.py`, `package/wireless/ath11k/*`, `J716fWifiStack.cpp`, `J716fWifiNet.cpp`, BSD-2-Clause-Patent).
- **Kernel Wi-Fi stack**:
  - `scripts/build-enuma-ath11k-wifi.py` cross-compiles 113 objects (`arm64-apple-ios17.0`, `_nwk` symbol isolation) into `enuma/.bk-cache/ath11k-out/libEnumaAth11kWifi.a` (`1,949,584 B`), pinned as an external input in `profiles/enuma/profile.json`.
  - `package/wifi/EnumaWifiDriver.cpp`: exports `enuma_wcn_dma_arena()` (64 MiB, 8 MiB-aligned `<4 GiB` physical DMA arena at `0xB8000000..0xBC000000`, strictly above RAMOOPS `0xB0000000..0xB0400000` and below `gPhysBase = 0xC0000000`, 0-byte overlap with Stage 2b `[0x16A200000..)`), `enuma_wcn_wifi_prepare_for_ath11k()` (reuses verified `Sm8250Pcie.c` link/BAR0 bring-up with SMMU CB6 kept in 1:1 bypass and ASPM/L1SS disabled), and routes `enuma-wifi=1` to `ath11k` by default (`enuma-wifi-legacy=1` fallback preserved).
  - `package/wifi/EnumaAth11kStack.cpp`: bridges SM8250 PCIe0 (`DBI 0x60000000`, `CFG 0x60100000`, `BAR0 0x60300000`, DesignWare iMSI **SPI 141**), embedded QCA6390 firmware (`amss20.bin`, `m3.bin`, `bd_k81.elf`), and `org.unixnu.wifi.control` `kern_control` socket.
  - `package/wifi/EnumaAth11kNet.cpp` (`.late.o` with `__mod_init_func` stripped): owns `en0` + `IO80211Interface`/`IO80211Controller`/`IONetworkStack` + deferred `bpf_tap_in`/`bpf_tap_out` + link-settle worker.
  - `package/usb/EnumaUsbCdc.cpp`: `COM4 wifi` prints `enuma_wifi_stack_snapshot()`; `COM4 wifi-scan` runs `enuma_wifi_stack_scan_now()`.
- **Userspace `unixnu-wpa_supplicant 2.12` + `launchd.plist` overlay**:
  - Cross-compiled on `macos-vm` (`arm64-apple-ios16.5`, 4 KiB page-signed, `Identifier=org.unixnu.wifi.supplicant`, CDHash `5732d5b2eae2f5835bad8d38b29383940be34d0b`).
  - Merged `org.unixnu.wifi.supplicant` into stock `21H461` `/System/Library/xpc/launchd.plist` (verified stock CDHash `1dceadc2...`, merged detached 4 KiB CodeSignature CDHash `1f067427271be075459f1230b601cde2cdb66607`).
  - Packed into `.cache/firmware/adreno/gpuaddon.bin` (23 files, 27,247,504 B) and appended both CDHashes to `.cache/firmware/adreno/owner-trust.bundle` (5 owner entries, 61,556 B, `ValidTrustCaches` PASS).
  - `profiles/enuma/arkv-objects.py`: mounts `/private/var/ngpu/xpc -> /System/Library/xpc` and `/private/var/ngpu/wifi-bin -> /usr/libexec` when `enuma-wifi >= 1`.
- **Stage 2b follow-up included**:
  - Added `scripts/tests/test_enuma_memory_adoption.py` (6G/8G/12G SKU simulation + zero-overlap + `memory-outside=0` fallback, 3/3 PASS).
  - Refreshed WSL `PERL_SHA256` (`466b92db...`) and batched `ml_adopt_outside_memory()` (64 KiB probe + 2 MiB `vm_page_create`), reducing cold-boot `COM4` bring-up from ~115s to **21–26s**.

## Hardware Verification (`d0fd0840`, Xiaomi Pad 5 Pro 5G 8 GiB, `slot=a`)
- Verified boot image: `out/current/bootimg-0.bin` (`918877c88936c023a22f3dc2bf1a5b1c31008bcce0eb87ff42695465d9d26b2c`, 182,364 KiB), verified via temporary `fastboot boot` then flashed permanently to `boot_a`.
- **Boot & RAM**: `COM4_OPEN elapsed=21..26s`, `MEM max_mem=7166 MiB sane_size=6994 MiB outside=[0x16a200000..0x280000000) (4446 MiB)`.
- **Linux `ath11k` + MSI + DMA + `wpa_supplicant`**:
  - `WCN_WIFI_STACK: st=3 err=0 nw_stg=4(lerr=0) sta=1 dt=1/1 msi=821(att=1,rc=0,bits=0x000000fd) dma=42558K/42558K(fail=0) scans=1 bss=9 ch=102 mac=86:29:3c:be:6c:34`
  - `COM4 wifi-scan`: **`WIFI_SCAN_NOW bss=9`** — real dual-band 5 GHz (Ch 36 `5180 MHz`, Ch 48 `5240 MHz`) + 2.4 GHz (Ch 1 `2412 MHz`, Ch 7 `2442 MHz`, Ch 11 `2462 MHz`) WPA2/WPA/2 APs discovered live (`CU-5JFK-5G`, `CU-5JFK-5G-WiFi5`, `CU-5JFK`, `1307`, `Redmi_9078`, etc.).
  - `launchd_cache_loader` AMFI TrustCache check returned `IOReturn 0x0`; `unixnu-wpa_supplicant` connected on `org.unixnu.wifi.control` (`ctl=sess:1/conn:1/disc:0 acc=9 disp=9`); `wifid(45)` serviced 110 Apple80211 ioctls (`en0=1`, `fl=0x8803`).
- **Full-Stack Regression**: `DPU_DIRECT flips=4 slow=0 maxus=4688`, `AUDIO st=5 amps=8/8 lpass=5 AUDIO_UC open=1 clk=1`, `BB st=7`, `UFS hci=0x300 fua=1020 sense=0x0`, `PWRCTL ready=1`, `PSCI ready=1`, clean `reboot-fastboot`.
- **Pending Human Verification**: Joining a real encrypted WPA2 AP in Settings -> Wi-Fi and browsing in Safari.
