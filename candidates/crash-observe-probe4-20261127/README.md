# Crash observation probe v4 (2026-11-27)

Host-only candidate. It is the image running on the device
(`out/crash-observe-20261127-r2/boot.img`) with one source change: the
periodic framebuffer reporter no longer calls `enuma_ctl_dump()`,
`enuma_att_dump()` or `enuma_ipc_dump()`. Those three helpers only print the
`enuma-ctl:` / `enuma-att:` / `enuma-ipc:` groups; the record functions keep
updating the same counters. Every other output, the BP panels, the crash
observer, the lock protocol, ADT, trustcache, boot arguments and the r3 Data
seed are untouched.

Build under WSL root from the device repository:

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe4-20261127/build.py \
  out/crash-observe-probe4-20261127-r1
```

The recipe stages the r1 probe sources with this directory's
`EnumaBbScan.inc`, runs the ASan/UBSan fixture, pins the three recompiled
object mtimes before link, checks the extracted kernel (removed format
strings, retained reporter calls, panel rows, crash edges, forbidden APIs,
undefined symbols) and rebuilds `boot.img` from the r2 image so the kernel
member is the only change. A rebuild into the same output path is
byte-identical; a build into a different output path differs only in
2 bytes of `__TEXT` load-command metadata, `__LINKEDIT` and
`__PRELINK_INFO`, with every loadable code/data segment identical.

To rerun only the fixture against an existing output directory:

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe4-20261127/build.py \
  out/crash-observe-probe4-20261127-r1 --tests-only
```

Hashes, the member comparison, the string/disassembly checks, determinism and
the unverified scope are in
[`docs/crash-observe-probe4-20261127.md`](../../docs/crash-observe-probe4-20261127.md).
