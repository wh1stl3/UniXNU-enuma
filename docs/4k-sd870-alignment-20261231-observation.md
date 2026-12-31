# enuma 4K SM8250-AC (`#72` Tier-1 Alignment) Observation — 2026-12-31

- Device: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>`, SM8250-AC, iPadOS 17.7.11 `21H461`, arm64 4 KiB pages)
- Base commit: `UniXNU-enuma` `main @ 1f86749` (no feature branches, no edits to `../UniXNU/`, `../buildkit/`, `../nuwa/`, or `enuma/ISSUES.md`)
- Companion repos: `UniXNU-sm8250-common @ f346c56` (clean), `uefi-enuma` (clean)
- Default image config: `enuma-baseband=0`

## 1. Implemented `#72` Items

| Item | Change | Status |
| --- | --- | --- |
| `M5` (CCIDX) | `patches/xnu/arm64-ccidx-cache-info.patch` (`osfmk/arm/cpuid.c`): decode 64-bit `CCSIDR_EL1` under ARMv8.3 `FEAT_CCIDX` for L1I/L1D/L2 geometry & `vm_cache_geometry_colors` | Merged & booted live |
| `M5` (`HAS_16BIT_ASID`) | `enuma-arm64-16bit-asid.patch` (`#define HAS_16BIT_ASID 1`) | **Deferred (bisect-proven boot hang)** — see §2 |
| `M2` | `patches/xnu/native-ktrace-bg-policy.patch` (`bsd/kern/kern_ktrace.c`): disable background `tailspind` `ktrace/kperf` sampling by default (`ktrace-bg=1` opt-in) | Merged & booted live |
| `M3` | `profiles/enuma/outside-mem-objects.py` (`osfmk/arm64/machine_routines.c`): default `powergate_latency = 12000ULL` ns when PE leaves it `0` | Merged & booted live |
| `D1` | `profiles/enuma/kern-memorystatus-object.py` (foreground settle `250ms -> 750ms`, `_s < 10` -> `_s < 30`) + `patches/xnu/enuma-corpse-min-mb.patch` (`osfmk/corpses/corpse.c`, `jetsam-corpse-min-mb=1024`) | Merged & booted live |
| `D8` | `profiles/enuma/vm-fault-object.py`: clear vnode CS validation bitmap (`CS_BITMAP_CLEAR`) and `return;` after `cs_text_fixup_page()` | Merged & booted live |
| `D9` | `patches/xnu/enuma-perf-strip-dev-lse.patch` (strip `pgzalloc` from `VM_DEV`) + `scripts/rebuild-sheng-ufs-generated-20261202.py` (remove hardcoded `CONFIG_PROB_GZALLOC`) + `io-memory-descriptor-object.py` cache invalidation | Merged & booted live |
| `D7` | `package/power/EnumaThermal.{h,cpp}` + `EnumaThermalCore.c` + `test_thermal.c`: decouple CPU and GPU thermal domains (`enuma_thermal_eval_gpu_level()`), shorten poll interval `500ms -> 250ms` | Merged & booted live |

## 2. `HAS_16BIT_ASID 1` Bisect Finding (`xnu-10063` 4K)

- Initial `#72` build with `#define HAS_16BIT_ASID 1` passed all 7 WSL gates (`182,534,144 B`), passed `pmap_bootstrap()` and `EnumaUsbCdc` USB enumeration (`VID_1209&PID_316D`), then **hung on the Apple logo progress bar** (`COM4.Open()` returned `"A device attached to the system is not functioning"`).
- Checked `.bk-cache/incremental/xnu-objects/work/tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/`: `assym.s`, `cpu.o`, `cswitch.o`, `locore.o`, `pmap.o`, `sleh.o`, and `start.o` were all freshly rebuilt (`09:14:33–09:14:40`), ruling out stale incremental objects.
- **Bisect Round 1**: commenting out `#define HAS_16BIT_ASID 1` while keeping all other `#72` changes (`M5` CCIDX, `M2`, `M3`, `D1`, `D8`, `D9`, `D7`) booted cleanly to `COM4_READY` in **`16s`** and reached Home screen normally.
- Resolution: cleanly removed `patches/xnu/enuma-arm64-16bit-asid.patch` and its unused `HAS_16BIT_ASID` guard hunks from `patches/xnu/series`, `profiles/enuma/arm64-cpu-object.py`, `profiles/enuma/outside-mem-objects.py`, `profiles/enuma/profile.json`, and `scripts/tests/test_enuma_patch_classification.py`. Zero dead patches left on `main`.

## 3. Live A/B Telemetry (`COM4`, `fastboot boot out/current/bootimg-0.bin`)

| Metric | Baseline (`1f86749`) | `#72` (w/o `HAS_16BIT_ASID`) | Delta / Note |
| --- | --- | --- | --- |
| Boot to `COM4_READY` | — | **`16s`** | Clean boot, zero panics |
| Bilibili 120 Hz Home Scroll (8 swipes) | `85.5–99.0 fps`, `p50=8.40–8.45ms`, `p95=16.96–23.86ms`, `p99=17.24–34.11ms`, `>33.3ms=1–5` | **`100.7 fps (9.92ms)`**, `p50=8.36ms`, `p95=16.83ms`, `p99=24.48ms`, **`>33.3ms=0`** | **`+1.7..+15.2 fps`**, `>33.3ms` janks dropped to **`0`** (`BO_METH free +8`) |
| `PROF_FP` during cold launch (Bilibili) | `fault_us=3.21s` (Douyin #1) | `fault_us=1.50s`, `dec_us=58.7ms` (`31,111` decrypted pages) | Hardware AES healthy |
| `D7` GPU thermal decoupling | CPU hotspot could cap GPU | `silver=64.2C gp=69.6C gpu=51.8C ddr=52.9C batt=28.0C \| cap cpu=0/0/0M gpu=7` (also idle `gp=56.1C gpu=42.8C cap gpu=7`) | Cold GPU stays uncapped |
| `PROF_CS4K` | `28/28` hits (`9,928,704 B`) | **`28/28` hits** (`cache_misses=0`, `9,928,704 B`) | Zero regression |
| `GPU_REC` / `VENUS` | `n=0` / `err=0x0 sfail=0x0/0x0` | **`GPU_REC n=0`**, **`VENUS st=3 err=0 hfi=ok smmu=0 sfail=0x0/0x0`** | Zero regression |
| Home Idle (`25s`) | `GPU lvl=1`, `0–(-49) mA` | **`GPU lvl=1`**, **`BATT_FG m_ma=0 mA`, `m_soc=100%`, `m_t=28C`**, `T=57/45/28 th=0` | Within `<= 100 mA` idle limit |
| `DPU` / `WIFI` / `UFS` | Healthy | `DPU_DIRECT flips=2623 mfail=0`, Wi-Fi ARP active, `UFS hci=0x300 sense=0x0` | Zero regression |

### Follow-Up Notes (`#59`)
- `GPU_METH_US` during `enuma` session still shows `BoFree` averaging `~1.29 ms/call` (`free=319`, `412,027 us`, vs earlier `845 us/call` on `2,567` calls). `NativeAdrenoMemory::discardSystem(&freed)` is already executed outside `g.lock` in `profiles/enuma/binding_gpu.py`; the remaining latency is inside page unwiring/freeing and `waitRetireIdleLocked()` retries under `kIOReturnBusy`.
- Douyin icon coordinate was not directly hit in this session (tapping `(1945, 1500)` opened Bilibili after wake). Douyin cold-start / vertical-scroll re-measurement and WeChat 2nd-launch PSO check remain open for the next targeted session.

## 4. Full 7 WSL Gates (`profiles/enuma/run-build.sh --verify`)

- `[1/7]` ext4 bind mounts: `.bk-cache -> ext4`, `.bk-work -> ext4` — **PASS**
- `[2/7]` `bk check inputs --profile profiles/enuma/profile.json --deny-history`: `523 unique files, 0 failures, 0 historical dependencies` — **PASS**
- `[3/7]` `buildkit` build: `BUILD_ELAPSED_SEC=454`, `partial=false` — **PASS**
- `[4/7]` `out/current/bootimg-0.bin`: **`182,534,144 B` (`174 MiB <= 176 MiB`, `HEADROOM=2,015,232 B`)** — **PASS**
- `[5/7]` Default `enuma-baseband=0` — **PASS**
- `[6/7]` `porting-record.py check`: `14 structured areas checked` — **PASS**
- `[7/7]` Host C ASan+UBSan: **`PASS=31 FAIL=0`**; Python `unittest`: **`Ran 104 tests in 1.867s, OK (skipped=2)`** — **PASS**
- Overall: **`ALL_ENUMA_GATES_PASS`**
