# keystore-panel-20261127

Host-only candidate derived from `out/keystore-restore-20261127-r1/boot.img`.
It changes observation only:

- `package/EnumaKeyStoreProbe.cpp` publishes `reg`/`published`/`matched`/
  meta-class/`aksid` through `package/EnumaAksReport.h` instead of printing
  four one-shot `enuma-aks:` lines. Registration, start, match and identity
  read order/conditions are unchanged.
- `sample.inc` renders the fixed diagnostic row `main[21]` from that struct.
  `main[21]` and `main[30]` were never written before; rows 22-29 stay the
  crash panel, and `PANEL_ROWS`/`DISPLAY_ROWS`/`panel_logs` are untouched.
  A probe that never ran shows `AKS: not observed`.
- `EnumaBbScan.inc` is the reviewed probe-v4 text: the periodic
  `enuma-ctl:`/`enuma-att:`/`enuma-ipc:` calls are no longer produced; their
  record functions and all other output stay.

Only `Payloads/kernel.macho` is replaced in the boot image.

Run under WSL root:

```
/home/wh1stl3/.local/bin/python3.11 -B candidates/keystore-panel-20261127/build.py \
  out/keystore-panel-20261127-r1
/home/wh1stl3/.local/bin/python3.11 -B candidates/keystore-panel-20261127/build.py \
  out/keystore-panel-20261127-r1 --pass2
```

See `docs/keystore-panel-20261127.md` for the artifacts, checks and limits.
