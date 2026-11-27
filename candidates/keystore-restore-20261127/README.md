# Keystore wiring restore (2026-11-27)

Host-only repair of a compile-flag regression. The kernel in
`out/crash-observe-20261127-r2/boot.img` links
`out/bootprogress-full-link-20261125-r6/bsd_init.o`, which was compiled without
`-D XNU_ENUMA_KEYSTORE=1`. `bsd_init.c` guards the `enuma_keystore_probe()` call
with that macro, so the call is absent and the `sheng-aks=1` boot argument has no
effect even though the probe object is force-loaded.

This recipe recompiles that one object with the recorded r6 command plus the
same `-D XNU_ENUMA_KEYSTORE=1` spelling r40/r64 used, relinks with the
crash-observe r1 file list, prelinks with the r1 arguments, and repacks the r2
image replacing only `Payloads/kernel.macho`. Boot arguments, ADT, trustcache,
display, diagnostic page, crash probe and the r3 seed
`2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` stay
byte-identical.

Build under WSL root from the device repository:

```
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-restore-20261127/build.py out/keystore-restore-20261127-r1
# same-path second build:
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-restore-20261127/build.py out/keystore-restore-20261127-r1 --pass2
```

The recipe compiles a control object without the macro and refuses to continue
unless the only changed functions are `_bsd_autoconf` and `_bsd_init` and each
gains only the `KERN_SUCCESS` guard plus the probe call. It also requires exactly
one `_enuma_keystore_probe` call in `_bsd_init` of the kernel read back from
`boot.img`, both probe symbols resolved and zero undefined symbols.

Hashes, member comparison, segment diff and unverified scope are in
[`docs/keystore-restore-20261127.md`](../../docs/keystore-restore-20261127.md).
