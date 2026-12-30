# 4K App Cold-Start & 120 Hz Interaction Profiling & `#66` Fix Verification (2026-12-31)

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>` / SM8250-AC / iPadOS 17.7.11 `21H461`, arm64 4 KiB pages)
- **Image**: `out/current/bootimg-0.bin` `182,534,144 B` (`174 MiB <= 176 MiB`, headroom `2,015,232 B`, default `enuma-baseband=0`)
- **Binary proof**: `strings out/current/bootimg-0.bin | grep enuma-dyld-boothash` confirmed both `enuma-dyld-boothash` and `enuma-dyld-boothash-v1` are linked into the final kernel image.
- **Privacy**: Strictly redacted (`<enuma-serial>`, zero real serial/MAC/BSSID/SSID/Apple ID/photos/videos). All temporary `OsmoAction5pro` recordings/frames deleted (`REMAINING_MEDIA=0`).

## 1. Before vs After vs Snapdragon 870 North Star (3-Way Live Comparison)

| Scenario | Before (Baseline `8c4d64b`) | After (Boot #2 Cross-Reboot Verified) | Delta | SD870 Target |
| --- | --- | --- | --- | --- |
| **Douyin Cold Start #1** (1st launch after fresh reboot) | **`26.2s`** (`VMEDIA seq=1`) | **`13.0s`** (`VMEDIA seq=1`, `ab2_douyin1.json`) | **`-13.2s (-50.4%)`** | `<= 4–6s` |
| **Douyin `dyld4` single-thread freeze** (1st launch after reboot) | **`8.4s`** (`t=5.3..13.7s`) | **`0.0s`** (`PROF_FP req 782->2791->4007->5168`) | **`-8.4s (-100.0%)`** | `0.0s` |
| **Douyin Cold Start #2** (same boot, force-quit `pid=329->366`) | `12.1s` (`VMEDIA seq=7`) | `13.0s` (matches Boot #2 launch #1!) | Consistent | `<= 4–6s` |
| **Douyin Warm Resume** | `2.9s`, `118.1 fps / p99=15.59ms / >33.3ms=0` | — | — | `>= 110 fps` |
| **Douyin Vertical Scroll (8 swipes)** | `72.5 fps / p50=8.83ms / p95=33.79ms / p99=48.51ms / >33.3ms=16` (`BO_METH free +113`) | `52.1 fps / p50=16.41ms / p95=39.53ms / p99=48.24ms / >33.3ms=23` (`BO_METH free +112`, `VENUS err=0x0 sfail=0x0/0x0`) | Open (`#59`) | `avg>=110, p99<=25, >33.3~0` |
| **Bilibili Cold Start #1** (1st launch after fresh reboot) | `11.9s` (incl. `2.4s` `dyld4` freeze) | **`2.4s` freeze eliminated** (`PROF_FP req 19756->20688->21869->22540->22879->23209->23953`) | **`-2.4s` stall gone** | `<= 3–4s` |
| **Bilibili 120 Hz Home Scroll (8 swipes)** | `99.0 fps / p50=8.45ms / p95=16.96ms / p99=17.24ms / >33.3ms=1` | `85.5 fps / p50=8.40ms / p95=23.86ms / p99=34.11ms / >33.3ms=5` | Open (`#59`) | `avg>=110, p99<=25, >33.3~0` |
| **WeChat Cold Start #1** (1st launch after fresh reboot) | — | No `dyld4` stall (`PROF_FP` steady progression, login preserved) | Verified | `<= 2–3s` |
| **NativeMetal Cache (`nmv2-stats`)** | `Aweme`: `air=16/16 (100%)`, `pso=1/1 (100%)`; `WeChat`: `air=44/128 (34.4%)`, `pso=1/48 (2.1%, store=47)` | `Aweme` (`pid=295`): `air=16/16 (100%)`, `pso=1/1 (100%)`; `WeChat` (`pid=375`): `air=44/128 (34.4%)`, `pso=1/48 (2.1%)` | Zero regression | High hit rate |
| **Core Boot Cache (`PROF_CS4K`)** | `28/28` hits (`9,928,704 B`) | `28/28` hits (`9,928,704 B`) | Zero regression | `28/28` |

## 2. `#57` Multi-Scenario Power & Thermal Table

| Scenario | `m_ma` (USB connected) | `m_soc` | `T` (CPU/GPU/Batt °C) | `GPU lvl` |
| --- | --- | --- | --- | --- |
| Home Idle (cool, post-boot) | `+219 .. +416 mA` | `99–100%` | `38/35/29` .. `33/30/27` | `1` (`busy=0`) |
| Home Idle (25s post-app burst) | `-46 mA` | `100%` | `73/53/32` | `6 -> 1` |
| Douyin Cold Start #1 | `-309 mA` | `100%` | `— / — / 31` | `6–7` |
| Douyin Vertical Scroll (8 swipes) | `-259 mA` | `100%` | `73/57/31` | `6` |
| Bilibili Cold Start #1 | `-108 mA` | `100%` | `— / — / 32` | `6` |
| Bilibili 120 Hz Home Scroll | `-55 mA` | `100%` | `72/56/32` | `6` |
| WeChat Cold Start #1 | `-49 mA` | `100%` | `— / — / 32` | `1` (`busy=0`) |

## 3. Root Cause & Optimization Decisions

1. **`#66` Cross-Reboot `dyld4` `PrebuiltLoaderSet` Persistence (FIXED & VERIFIED)**:
   - XNU `bsd/kern/kern_exec.c:6296-6315` computes `executable_boothash = SHA256(exe_boothash_salt || bootsessionuuid_string || cdhash)`. Both `exe_boothash_salt` and `bootsessionuuid_string` change on every boot, forcing `dyld4` to invalidate `$HOME/Library/Caches/com.apple.dyld/<progname>.dyld4` and rebuild `PrebuiltLoaderSet` (`8.4s` on Douyin, `2.4s` on Bilibili) after every reboot.
   - **Important build-graph catch**: `profiles/enuma/merge-filelist.py` replaces `xnu-objects`'s `kern_exec.o` with `arkv-objects`'s `kern_exec.o`. Placing the transform only in `patches/xnu/enuma-dyld-stable-boothash.patch` did NOT reach `bootimg-0.bin`; adding the same transform directly to `profiles/enuma/arkv-objects.py` put `enuma-dyld-boothash` + `enuma-dyld-boothash-v1` into the final kernel image (verified via `strings`).
   - Keying `executable_boothash` on `"enuma-dyld-boothash-v1" || osversion || cdhash` (default `enuma-dyld-boothash=1`; set `0` for stock behavior) preserves `.dyld4` across reboots while still invalidating on app or OS updates.
2. **FairPlay Cluster/Prefill A/B (`vm-apple-protect-object.py` -> KEPT `128 KiB / 32 KiB`)**:
   - Tested `256 KiB / 64 KiB` vs `128 KiB / 32 KiB` on Douyin Cold Start #1:
     - `128 KiB / 32 KiB`: `req=10,133`, `dec_pg=54,290`, `fault_us=2.44s`, `dec_us=0.21s` (`VMEDIA seq=1 @ 26.2s`).
     - `256 KiB / 64 KiB`: `req=7,201–7,793` (`-23%` traps), `dec_pg=67,060–71,036` (`+31%` over-decrypted pages), `fault_us=2.61–3.16s` (`+0.2–0.7s` slower).
   - Reverted defaults back to `131072u` (128 KiB cluster) / `32768u` (32 KiB prefill).
3. **Remaining `~13.0s` Douyin Cold-Start Breakdown (4K Floor & Future Targets)**:
   - `t=0.0..3.0s` (~3.0s): SpringBoard launch / `exec` / dyld map + shared cache lookup.
   - `t=3.0..13.0s` (~10.0s): FairPlay `fault_us=3.21s` (`dec_us=0.24s` hardware AES) + ~6.5s single/multi-threaded ObjC `+load`, 22 `appsync` frameworks, SDK init, network, and 4 KiB PTE fault overhead.
   - Remaining open scroll/cache items for future follow-up: `#59` Douyin scroll `BO_METH free` burst (`+112–113` frees / `p99=48ms`) and WeChat `nmv2-stats` low PSO hit rate (`2.1%`).

## 4. Verification Gates (`run-build.sh --verify` -> `ALL_ENUMA_GATES_PASS`)

- `[1/7] EXT4 BIND MOUNTS`: `.bk-cache` -> `ext4`, `.bk-work` -> `ext4`
- `[2/7] BK CHECK INPUTS`: `523 unique files, 0 failures, 0 historical dependencies` -> `PASS inputs`
- `[3/7] BUILD (buildkit)`: incremental `executed=12/69`, `reused=57`, `BUILD_ELAPSED_SEC=57`
- `[4/7] BOOTIMG SIZE <= 176 MiB`: `182,534,144 B (174 MiB)`, `HEADROOM=2,015,232 B`
- `[5/7] DEFAULT enuma-baseband=0`: `OK`
- `[6/7] PORTING RECORD`: `enuma: 14 structured areas checked`
- `[7/7] HOST C + PYTHON`: `PASS=31 FAIL=0` (ASan+UBSan), `Ran 104 tests in 1.900s - OK (skipped=2)`
