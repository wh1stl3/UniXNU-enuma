# 4K App Cold-Start & 120 Hz Interaction Profiling Checkpoint (2026-12-31)

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>` / SM8250-AC / iPadOS 17.7.11 `21H461`, arm64 4 KiB pages)
- **Baseline Image**: `out/current/bootimg-0.bin` `182,534,144 B` (`174 MiB`, `enuma-baseband=0`, HEAD `8c4d64b`)
- **Status**: **Checkpoint committed on local `main` (paused pending user command; post-reboot live A/B verification deferred)**.
- **Privacy**: Strictly redacted (`<enuma-serial>`, zero real serial/MAC/BSSID/SSID/Apple ID/photos/videos). All temporary `OsmoAction5pro` recordings/frames deleted (`REMAINING_MEDIA=0`).

## 1. Stage 1 Baseline Measurements (vs Snapdragon 870 North Star)

| Scenario | Baseline Measured | SD870 Target | Key Telemetry |
| --- | --- | --- | --- |
| Douyin Cold Start #1 (1st launch after reboot, `pid=329`) | **`26.2s`** (`VMEDIA seq=1`) | `<= 4–6s` | `PROF_FP req=10,133`, `fault_us=2.44s`, `dec_us=0.21s`; **`8.4s` flat `PROF_FP` freeze** (`t=5.3..13.7s`, 3.187 GHz single-thread, `GPU lvl=1 busy=0`); `nmv2-stats-Aweme` `air=16/16 (100%)`, `pso=1/1 (100%)` |
| Douyin Cold Start #2 (same boot, force-quit via App Switcher, `pid=366`) | **`12.1s`** (`VMEDIA seq=7`) | `<= 4–6s` | **`8.4s` freeze -> `0.0s` (-100%)**; **`-14.1s (-53.8%)`** vs Cold #1; `PROF_FP +16,781`, `fault_us +2.37s`, `dec_us +0.17s` to `seq=7`; `nmv2-stats-Aweme` `air=16/16 (100%)`, `pso=1/1 (100%)` |
| Douyin Warm Resume (`pid=329`) | **`2.9s`** (`VMEDIA seq=6`) | — | `FRAMETIME avg=118.1 fps p50=8.34ms p95=15.18ms p99=15.59ms >33.3ms=0`, `m_ma=-150 mA` |
| Douyin Vertical Scroll (8 swipes) | `avg=72.5 fps`, `p50=8.83ms`, **`p95=33.79ms`**, **`p99=48.51ms`**, **`>33.3ms=16`** | `avg >= 110`, `p99 <= 25`, `>33.3 ~ 0` | `BO_METH free 288->401 (+113)`, `BO_MEM live 69M->129M`, `IMP_MEM 282M`, `VENUS err=0x0 sfail=0x0/0x0`, `m_ma=-86 mA`, `T=66/54/30°C` |
| Bilibili Cold Start (1st launch after reboot) | **`11.9s`** | `<= 3–4s` | Same single-thread 3.187 GHz stall (**`2.4s`**, `t=4.6..7.0s`), `PROF_FP +4,270`, `m_ma=+5 mA`, `T=31°C` |
| Bilibili 120 Hz Home Scroll (8 swipes) | `avg=99.0 fps`, `p50=8.45ms`, `p95=16.96ms`, `p99=17.24ms`, `>33.3ms=1` | `avg >= 110`, `p99 <= 25`, `>33.3 ~ 0` | `BO_MEM peak=185M`, `m_ma=+150 mA`, `T=31°C` |
| WeChat Cache (`nmv2-stats-WeChat`, `pid=375`) | — | — | `air=44/128 (34.4%, cold=84)`, `pso=1/48 (2.1%, miss=49, store=47)` |
| Home Idle | `GPU lvl=1`, `busy=0` | `GPU lvl=1` | `m_ma=+219..+416 mA` (USB charging), `T=27–29°C`, `PROF_CS4K cache_hits=28/28` |

## 2. Proven Root Cause of `#66` (`8.4s` Douyin / `2.4s` Bilibili Freeze)

- XNU `bsd/kern/kern_exec.c:6296-6315` computes `executable_boothash` as `SHA256(exe_boothash_salt || bootsessionuuid_string || cdhash)`.
- Because both `exe_boothash_salt` and `bootsessionuuid_string` are randomized on every boot, `dyld4` invalidates `$HOME/Library/Caches/com.apple.dyld/<progname>.dyld4` across reboots and rebuilds `PrebuiltLoaderSet` (`objc::findhash`: **`8.4s`** on Douyin, **`2.4s`** on Bilibili) on every first launch after reboot.
- Within the same boot, force-quitting Douyin (`pid=329` -> double `key home` App Switcher -> `swipe 1850 520 1850 50 180`) and relaunching (`pid=366`) proved `Aweme.dyld4` is saved, valid, and reused with **zero** `com.apple.dyld` sandbox denies in `klog`, eliminating the entire `8.4s` freeze (`26.2s -> 12.1s`).

## 3. Landed Stage 2 Changes (Build & Gates Verified, Live A/B Pending)

1. **`patches/xnu/enuma-dyld-stable-boothash.patch`** (appended to `patches/xnu/series`, pure `.c`, excluded from `headers`/`sdk-headers`/`xnu-compile-flags`/`prepared-sources`):
   - Adds cached boot-arg `enuma-dyld-boothash` (default `1`; set `0` for stock behavior).
   - When enabled, keys `executable_boothash` on `"enuma-dyld-boothash-v1" || osversion || cdhash` instead of per-boot `exe_boothash_salt || bootsessionuuid_string`. Any app update (`cdhash`) or OS update (`osversion`) still invalidates `.dyld4`, while normal reboots preserve it.
2. **`profiles/enuma/vm-apple-protect-object.py`**:
   - Raised default `enuma_ap_cluster_bytes()` `131072u -> 262144u` (256 KiB) and `enuma_ap_prefill_bytes()` `32768u -> 65536u` (64 KiB) to cut FairPlay page-fault/UPL round-trips (`fault_us ~2.4s` vs `dec_us ~0.21s`). Existing `enuma-ap-cluster` / `enuma-ap-prefill` boot-arg overrides remain intact.
3. **`scripts/tests/test_enuma_patch_classification.py`**:
   - Added assertions verifying `enuma-dyld-stable-boothash.patch` stays excluded from `headers`/`prepared-sources` and `vm-apple-protect-object.py` defaults to `262144u` / `65536u`.
4. **`profiles/enuma/profile.json`**:
   - Updated SHA-256 digests for `patches/xnu` and `patches/xnu/series`.

## 4. Verification Gates (`run-build.sh --verify` -> `ALL_ENUMA_GATES_PASS`)

- `[1/7] EXT4 BIND MOUNTS`: `.bk-cache` -> `ext4`, `.bk-work` -> `ext4`
- `[2/7] BK CHECK INPUTS`: `523 unique files, 0 failures, 0 historical dependencies` -> `PASS inputs`
- `[3/7] BUILD (buildkit)`: `executed=67/69`, `reused=2`, `BUILD_ELAPSED_SEC=435`
- `[4/7] BOOTIMG SIZE <= 176 MiB`: `182,534,144 B (174 MiB)`, `HEADROOM=2,015,232 B`
- `[5/7] DEFAULT enuma-baseband=0`: `OK`
- `[6/7] PORTING RECORD`: `enuma: 14 structured areas checked`
- `[7/7] HOST C + PYTHON`: `PASS=31 FAIL=0` (ASan+UBSan), `Ran 104 tests in 1.755s - OK (skipped=2)`

## 5. Pending Next Steps (On User Resume Command)

- Boot newly built `out/current/bootimg-0.bin` via `fastboot boot` (verify `fastboot -s <enuma-serial> getvar product` first) and run post-reboot A/B verification for Douyin Cold #1/#2 + scroll, Bilibili Cold #1 + 120 Hz scroll, WeChat cold start + cache, and `#57` multi-scenario power table.
- Investigate `#59` Douyin scroll `BO_METH free` burst (`+113` frees / `p99=48.51ms`) and WeChat `nmv2-stats` low PSO hit rate (`2.1%`).
