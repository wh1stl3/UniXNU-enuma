# Historical XNU object rebuild (2026-12-02)

Status: `self-checked`; no device operation, kernel link, or image build. The isolated patches reproduce historical candidate sources and are not registered in the default XNU series. They contain boot and concurrency changes; final deep review is pending.

## Inputs and scope

The XNU baseline is Git commit `d8b80295118ef25ac3a784134bcf95cd8e88109f`, read from the Git object database of `out/headers-20261202/experiment/source`; UniXNU is pinned at `693f5d9cae8a408dd18b39f3f9fdc4228c934241`. The 345 previously compared generated headers, the experiment's copied, modified source tree and fakeroot are described in `docs/xnu-headers-20261202.md`. This is not a clean-source build: other headers, candidate `.inc`/`.h` files, and the recorded compiler arguments still come from historical inputs. The script copies the candidate's adjacent `.inc` and `.h` files into its new output directory and retains the other recorded include paths. Dependencies are listed in the generated `.d` files.

The compiler is `/opt/unixnu-linux/llvm/bin/clang-24`, version `24.0.0git`, LLVM revision `58c46bae21181fb4240cf964461bea738d96d50e`. The generated contextual patches are against the raw XNU commit, **not** incremental patches against `patches/xnu/series`; applying both to the default series would duplicate or conflict with changes.

| Object | Historical candidate source | Baseline source SHA-256 | Candidate source SHA-256 | Isolated patch and SHA-256 |
|---|---|---|---|---|
| `kern_exec.o` | `out/keystore-panel-20261127-r1/kern_exec.c` | `1042d418406be6055b9ca8b2704d4b5cb5e618a04384f42ac9771d97c2b3ef72` | `2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c` | `patches/isolated/kern-exec-keystore-20261202.patch`, `a7ceb1c1e168cb8033b25d8824e617dab1e238aaf9a2c64733eab502fcfdeb38` |
| `video_console.o` | `out/bootprogress-lsw-exact-20261201-c/video_console.c` | `e99f3c4148118d0841fdb11bc6f6a1be7de6de76b2059dac342d6969c7742ec4` | `fdc3551e7ecedfa82c17894ad9a791b0a9516043e44968a13a2270e92bad9737` | `patches/isolated/video-console-lsw-20261202.patch`, `b117a1c440a3e98669059d74f2e1e7e99ddab24c7df1b2dc69650bcb20fb572e` |

The exec patch includes existing upstream/platform adaptations, owner Data preparation and candidate-specific exec/process observation including `EnumaBbScan.inc`. The 11-27 source has the `native_owner_data_prepare` call but **does not** contain the later `enuma_data_ark` call from `patches/xnu/enuma-data-ark.patch`; it therefore must not be treated as a reproduction of the current series' DataArk-enabled source. The console patch includes PID1 observer changes also represented in `patches/xnu/enuma-pid1-observer.patch`, plus the live renderer, lease and mapping changes. Overlap does not establish that all series hunks apply unchanged atop either candidate.

## Rebuild and comparison

Run in WSL Ubuntu-22.04 as root from the device repository, using a previously nonexistent output directory:

```sh
python3 -B scripts/rebuild-kernel-objects-20261202.py \
  --output-dir out/kernel-objects-rebuild-20261202/r2
```

The script reconstructs each source from `git show` of the pinned XNU commit and its isolated patch, checks the bytes against the named historical candidate, then replays that candidate's recorded compiler arguments with generated-tree paths and debug paths remapped. It records the complete compiler commands, logs and dependency files under the output directory. It compares each output's bytes against the pinned snapshot, and records hashes and elapsed compiler time in `result.json`.

| Object | Compiler time | Rebuilt and snapshot size | Rebuilt and snapshot SHA-256 | Byte comparison |
|---|---:|---:|---|---|
| `kern_exec.o` | 3.963 s | 607816 B | `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de` | equal |
| `video_console.o` | 6.026 s | 471984 B | `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a` | equal |

The first attempt used `python3.11`, which was not available in the WSL root environment; `python3` was available. The first actual build (`r1`) reproduced `kern_exec.o` but produced a 472288 B console object with SHA-256 `118224c2d87111a596021309e986c188aeb3d759fbe9b1f973b8989524f41fa1`: section sizes showed larger debug strings and line data. `r1` mapped the console's generated tree to the other object's historical root and overrode its recorded file-prefix mapping. Mapping each object to its own recorded root and preserving the console's `-ffile-prefix-map` eliminated the difference in `r2`. The final byte equality leaves no residual source, option, debug-path or compiler difference for these fixed inputs; it does not prove independently that all historical source and headers were generated from pins.

## Independent verification

In a new output directory rerun the command above, inspect both `equal` values and elapsed times, and independently run `cmp` and `sha256sum` for each produced object against the two historical snapshot paths. Inspect the `.d` files for remaining historical dependencies. From the UniXNU repository run `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main`. Independent verifier and deep reviewer have not run.
