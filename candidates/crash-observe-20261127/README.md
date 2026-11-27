# Crash observation probe (2026-11-27)

Host-only candidate. It starts from the display-chain r2 kernel objects and the
seedfix-systemgroup r2 boot image, recompiles only `kern_exec.o`, `kern_exit.o`
and `video_console.o`, then replaces only `Payloads/kernel.macho`. The r2
`Payloads/scratch-data.img` and all non-kernel members stay byte-identical.

Build under WSL root from the device repository:

```
/home/wh1stl3/.local/bin/python3.11 candidates/crash-observe-20261127/build.py \
  out/crash-observe-20261127-r1
```

The recipe runs the ASan/UBSan fixture automatically. To rerun only the fixture
against an existing output directory:

```
/home/wh1stl3/.local/bin/python3.11 candidates/crash-observe-20261127/build.py \
  out/crash-observe-20261127-r1 --tests-only
```

The seed-only derivation for the next device image is a second recipe; it
keeps this kernel and replaces only `Payloads/scratch-data.img`:

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-20261127/build-seed-r3.py out/crash-observe-20261127-r2
```

Details and hashes are in
[`docs/crash-observe-seed-r3-20261127.md`](../../docs/crash-observe-seed-r3-20261127.md).

The candidate collects the exit reason and, when both guards hold
(`p == current_proc()` and `find_user_regs(current_thread()) != NULL`), the raw
EL0 PC/LR in the existing `proc_prepareexit()` non-shadow block. Names come
from `proc_best_name()`. A fixed 32-entry table uses one leaf spin lock; the
panel renderer only takes a try-lock snapshot and writes `main[22..29]`.

Details, hashes, member comparison and the unverified scope are in
[`docs/crash-observe-20261127.md`](../../docs/crash-observe-20261127.md).
