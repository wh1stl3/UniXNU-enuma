# enuma 4K `#73` BOOT_ARGS + `#74` Freq/Power + `#72 D6/M4/D9/D2/M1` + `#59` App Perf Observation — 2026-12-31

- Device: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>`, SM8250-AC, iPadOS 17.7.11 `21H461`, arm64 4 KiB pages)
- Base commit: `UniXNU-enuma` `main @ 211defd` (no feature branches, no edits to `../UniXNU/`, `../buildkit/`, `../nuwa/`, reference repos, or `enuma/ISSUES.md`)
- Companion repos: `UniXNU-sm8250-common` (clean), `uefi-enuma` (clean)
- Default image config: `enuma-baseband=0`

## Stage 1 — `#73` `BOOT_ARGS` Slimming (`~966 B -> 164 B` perf / `177 B` full)

- Verified XNU `pexpert/gen/bootargs.c`: `PE_parse_boot_argn()` / `PE_parse_boot_arg_str()` only inspect command line (`PE_boot_args()`), never ADT `/defaults`.
- Added `patches/xnu/enuma-builtin-boot-args.patch` (weak `PE_builtin_boot_args[]` fallback; command line always wins).
- Added `package/power/EnumaBuiltinBootArgs.c` (compiled into `board-drivers` via `profiles/enuma/binding_board.py`) containing all migrated kernel switches (including `pmgr=2` since `ShengPlatformPower.cpp:85` still reads `pmgr=`, 8 `offline-*` flags, `enuma-cpufreq=2`, `enuma-wifi=1`, `enuma-bt=1`, `enuma-camera=2`, `vm_compressor=4`, etc.).
- Dropped exact defaults `armcpu-spi-ipi=0` and `dpu-ubwc=1`.
- Slimmed `profiles/enuma/boot_args.json` to Tier 1 essentials only (`-v`, `serial=3`, `native-ufs-root=1`, `sheng-pmgr=2`, `amfi_get_out_of_my_way=1`, `sheng-lite=1`, `-no_corpses`, `-no_slto_panic`, `enuma-gpu=1`, `sheng-data-persist=2`, `wallpaper-freeze=1`, `ca-free-wakeup=1`).
- Added `docs/boot-args-maintenance.md` and `scripts/tests/test_enuma_boot_args_budget.py` (wired into `.github/workflows/ci.yml`).
- Binary proof via `strings out/current/bootimg-0.bin`: confirmed `PE_builtin_boot_args` string and `vm_compressor=4` are linked into the final kernel.

## Stage 2 — `#74` Frequency & Power Fine-Tuning

- Added pure C11 header `package/power/EnumaFreqOptPolicy.h` + Host C ASan+UBSan test `package/power/test_freq_opt.c` (wired into `scripts/run_host_c_tests.sh` and `.github/workflows/ci.yml`):
  - **GPU DCVS (`EnumaGpuStage1.cpp`)**: `active_floor` hold `1000 ms -> 300 ms`, up-ramp `span` `1 -> 3` frames, `deep_idle` `2000 ms -> 500 ms`, `L7` busy threshold `300‰ -> 450‰`.
  - **DDR BCM 3-tier (`EnumaGpuStage1.cpp`)**: `enuma_ddr_bcm_encode_votes()` encodes `TIER_IDLE (0x0, acv=0)` for true idle release, `TIER_MID (0x1000, acv=0)`, and `TIER_HIGH (0x3fff, acv=0x8)` only at high bandwidth.
  - **Bright-idle CPU OPP 0 & boost windows (`EnumaCpuFreq.cpp`)**: relaxed bright-idle floor from `35/30/30/35%` to **`0%` (`OPP 0`)**; tightened touch burst `550 -> 250 ms`, touch tail `1000 -> 600 ms`, launch boost `1500 -> 900 ms`.
  - **WI run-gap filter**: `EnumaSchedPolicy.h` already enforces `ENUMA_WI_MAX_FRAME_NS = 35 ms` (`< 50 ms`), filtering 10 Hz clock ticks while preserving 120 Hz scroll (covered by `test_wi_run_gap_filter`).
  - **Dynamic Prime parking**: 200 ms hysteresis (`enuma_prime_park_update()`) parks Prime CPU 7 (`out_p = 0`) during bright-idle / light scroll with immediate unpark on touch/launch/miss/load burst.
- **Live proof on `enuma`**:
  - Bright-idle frequencies observed directly on `COM4`: **`CPU=300/710/844 L3=300 | GPU lvl=1 busy=0 | PROF_DDR active=0`** (Silver `300 MHz`, Gold `710 MHz`, Prime `844 MHz`, L3 `300 MHz` all at OPP 0, DDR truly released!).
  - Idle current improved to **`BATT_FG m_ma=+168 mA` (charging at `99%`, `m_t=30°C`)** (and `-35 mA` / `-99 mA` during transitional frames — well within `<= 100 mA` discharge limit).

## Stage 3 — `#72 D6` (EL1 `FEAT_SSBS`) + `#72 M4` (GPU Hurry-Speed) + `#72 D9` Remaining

- **`D6`**: added `patches/xnu/arm64-el1-ssbs-default.patch` (`osfmk/arm64/proc_reg.h` `SCTLR_DSSBS_DEFAULT = SCTLR_DSSBS` on `ARM64_BOARD_CONFIG_BCM2837`; `osfmk/arm64/start.s` sets `PSTATE.SSBS=1` after runtime `ID_AA64PFR1_EL1.SSBS >= 2` check). Booted cleanly in `2s` to `COM4_READY`.
- **`M4`**: added pure C11 header `package/gpu/EnumaGpuHurryPolicy.h` + Host C ASan+UBSan test `package/gpu/test_gpu_hurry.c` (32-frame sliding window bitmask; `>= 3` late/overrun frames assert `5 s` hurry boost gated by `D7` GPU thermal cap). Wired into `EnumaGpuStage1.cpp`.
- **`D9` remaining**: switched `vm_compressor=4` in `PE_builtin_boot_args[]` (booted cleanly, cmdline override `vm_compressor=2` preserved). `-Os` kernel flag deferred (not enabled blindly to avoid regressing 4K hot paths).

## Stage 4 — `#72 D2 + M1` (`NativeMetal`) & `#59` `BoFree`

### `D2` Verification (`mac-mini` `~/nm-enuma-build`)
All `D2` upgrades are **already present** in `enuma`'s `NativeMetal` (`e2de9e2`):
- `cpp/air-to-nir/src/air_cache.cpp`: `0777` dir (L265/L269), `0666` file (L960/L965/L975), atomic `rename` (L987).
- `objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`: LRU cap `1024 MiB` default / `1536 MiB` shared (`com.nativeadreno.metal`, `backboardd`, `springboard`, L920–933).
- `NMV2AsyncPipelinePool`: bounded to `4` threads / `4 MiB` stack (`4u << 20`) + `std::deque` O(1) dequeue (L12683–12758).

### Single-Variable `M1` A/B (`supportsMemorylessRenderTargets`)
- Caught a build-cache hygiene issue during A/B: `profile.json` `payload-base` did not declare `.cache/firmware/adreno/gpuaddon-nativemetal.bin` as an input, so the `payload-base` node had to be evicted manually when swapping bundles (`CDHash=81df12fb...`).
- **A/B result**:

| Metric | `M1=NO` (kept) | `M1=YES` (reverted) | Delta |
| --- | --- | --- | --- |
| SpringBoard `BO_OWN pid=58` (idle after boot) | **`10,236K`** (`cnt=10`) | `40,344K` (`cnt=10`) | **`+29.4 MiB` (`3.94×` inflation)** |
| Global `BO_MEM live` (idle) | **`22 MiB`** | `51–104 MiB` | **`2.3–4.7×` inflation** |
| Visual corruption / `GPU_REC` | None, `n=0` | None, `n=0` | — |

- **Decision**: consistent with `nuwa`'s negative result, **reverted `M1` back to `return NO;`** both on `mac-mini` and in the staged `gpuaddon-nativemetal.bin` / `out/current/bootimg-0.bin`.

### `#59` `BoFree` Breakdown
- Live `COM4 gpu` snapshot during Batch A session (`BO_METH alloc=446 free=895`):
  - `GPU_METH_US alloc=18,861 us` (**`42 us/alloc`**)
  - **`GPU_METH_US free=968,047 us` (`1,082 us/free`, `2.78×` total `sub19=348,754 us`)**
  - `GPU_RETIRE n=0 r3=6433`, `GPU_REC n=0`
- `NativeAdrenoMemory::discardSystem(&freed)` is already executed outside `g.lock` in `profiles/enuma/binding_gpu.py`. Remaining latency is dominated by page unwiring/freeing and `waitRetireIdleLocked()` retries under `kIOReturnBusy` (tracked for dedicated async-unwire batching next).

## Stage 5 — Live 3-App Results (`COM4`, exact icon coords via `COM4 snap`)

Exact Dock coordinates calibrated from pure read-only `COM4 snap preview`: **WeChat `(1744, 1500)`**, **Bilibili `(1945, 1500)`**, **Douyin `(2153, 1500)`**.

| Scenario | Result | Key Counters |
| --- | --- | --- |
| Boot to `COM4_READY` | **`2s`** (post-UEFI) | Zero panics, `WIFI rate=1200.9`, `AUDIO st=5 amps=8/8`, `DPU mfail=0`, `UFS sense=0x0` |
| Douyin Cold Start #1 (`2153, 1500`) | **`VMEDIA seq=1` at `13.0s`** | Zero `dyld4` freeze, `fault_us=3.27s`, `dec_us=128ms`, `GPU_REC n=0`, `VENUS err=0 sfail=0` |
| Douyin 8-swipe Vertical Scroll | `35.8 fps (27.87ms)` / `p50=27.12ms` / `p99=48.49ms` / `>33.3ms=49` | `VENUS seq=1→5 err=0 sfail=0`, `BO_METH free +106` (`248→354`), `GPU_REC n=0` |
| Bilibili 8-swipe Home Scroll (`1945, 1500`) | `84.9 fps (11.76ms)` / `p50=8.33ms` / `p99=36.38ms` / `>33.3ms=7` | `GPU_REC n=0`, `VENUS err=0 sfail=0` |
| WeChat Cold Start (`1744, 1500`) | Smooth `PROF_FP` progression, zero crash | `BATT_FG m_ma=-75 mA`, `GPU_REC n=0` |
| `nmv2-stats` (`Aweme`) | **`air=16/16 (100%)`**, **`pso=1/1 (100%)`** | `pid=343`, `cold=0` |
| `nmv2-stats` (`bili-hd2`) | **`air=1/1 (100%)`** | `pid=359`, `cold=0` (prior `pso`: `q=1 hit=0 store=1`) |
| `nmv2-stats` (`WeChat`) | `air=44/128 (34.4%)` prior, `pso=1/48 (2.1%, store=47)` prior | Fresh `pid=375` `air=0/1` on short launch; 2nd-launch PSO hit check remains open |
| Home Idle (`#74` active) | **`CPU=300/710/844 L3=300 | GPU lvl=1 | PROF_DDR active=0`** | `PROF_CS4K 28/28`, `BATT_FG m_ma=+168 mA` (`99%`, `30°C`) |

## Full 7 WSL Gates (`profiles/enuma/run-build.sh --verify`, final `M1=NO` image)

- `[1/7]` ext4 bind mounts: `.bk-cache -> ext4`, `.bk-work -> ext4` — **PASS**
- `[2/7]` `bk check inputs --profile profiles/enuma/profile.json --deny-history`: `527 unique files, 0 failures, 0 historical dependencies` — **PASS**
- `[3/7]` `buildkit` build: `executed=["payload-base", "bootimg"]`, `BUILD_ELAPSED_SEC=10`, `partial=false` — **PASS**
- `[4/7]` `out/current/bootimg-0.bin`: **`182,534,144 B` (`174 MiB <= 176 MiB`, `HEADROOM=2,015,232 B`)** — **PASS**
- `[5/7]` Default `enuma-baseband=0` — **PASS**
- `[6/7]` `porting-record.py check`: `14 structured areas checked` — **PASS**
- `[7/7]` Host C ASan+UBSan: **`PASS=33 FAIL=0`**; Python `unittest`: **`Ran 106 tests in 1.861s, OK (skipped=2)`** — **PASS**
- Overall: **`ALL_ENUMA_GATES_PASS`**
