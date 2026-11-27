# Crash observation probe v2 (2026-11-27)

Host-only candidate. It is the r1 probe (`candidates/crash-observe-20261127/`)
with one change: the four fixed crash rows are re-pointed to
`mobileactivationd`, `containermanagerd`, `securityd` and `lsd` instead of
`mobileactivationd`, `launchd`, `backboardd` and `SpringBoard`. The legacy
three-slot display/run-state classify, the capture points, both PC/LR guards,
`proc_best_name()`, the table fields, the lock protocol, the dynamic slots and
the `main[22..29]` budget are untouched.

Build under WSL root from the device repository. The recipe starts from
`out/crash-observe-20261127-r1/boot.img`, rebuilds only the kernel and replaces
only `Payloads/kernel.macho`; the r2 Data seed and every other member stay
byte-identical.

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe2-20261127/build.py \
  out/crash-observe-probe2-20261127-r1
```

The recipe runs the ASan/UBSan fixture, checks the extracted kernel (panel row
names, legacy classify strings, edges, forbidden APIs, undefined symbols) and
pins the three recompiled object mtimes before link so two fresh builds are
byte-identical. To rerun only the fixture against an existing output directory:

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe2-20261127/build.py \
  out/crash-observe-probe2-20261127-r1 --tests-only
```

Hashes, the member comparison, the determinism finding and the unverified scope
are in
[`docs/crash-observe-probe2-20261127.md`](../../docs/crash-observe-probe2-20261127.md).
