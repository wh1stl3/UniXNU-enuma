# Fixed Data seed on the display-chain r2 image: host build (2026-11-27)

`self-checked`, host only. No device access, claim, flash, push or stage change.
This repack changes one payload member; it does not verify Data ownership,
mount or persistence at runtime.

Baseline: `out/bootprogress-display-chain-20261126-r2/boot.img`, 169,951,232 B,
SHA-256 `6533f27e784037cd479d905dff5d732ad01e0398770b90a7ecf59006fe3533af`
(the image flashed to `boot_b` on 2026-11-26,
`docs/bootprogress-display-chain-r2-flash-20261126.md`).

## Change

Only `Payloads/scratch-data.img` in the payload FAT image is replaced:

| | old `data.dbr` | new `data.fixed.dbr` |
| --- | --- | --- |
| bytes | 1,142,976 | 1,224,896 |
| SHA-256 | `c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470` | `baba5f74d442d55301442f3f879518a05f081e04b03dba37aa08209c446087e2` |

The new file is `out/data-seed-macos-20261119/data.fixed.dbr`. Its provenance
is `docs/seed-ownership-fix-20261124.md`; the packed hash is also recorded in
`docs/enuma-r66-seedfix-host-20261124.md`. The file was not regenerated,
edited or APFS-re-verified in this round; only its SHA-256 and size were
rechecked. The build set that file's mtime to the FAT epoch, content unchanged.

The kernel, ADT, trustcache, `unixnu.toml` (all boot arguments), the UEFI FD
(`e524988b…`) and the DTB (`42d36a00…`) are copied unchanged. No kernel
compile, link, prelink or firmware build ran; `bootimg` recompiled only the
BootShim and the resulting kernel field is byte-identical to the baseline.

## Build

Fresh ignored output `out/seedfix-display-chain-20261127-r1/`: the baseline
`payload.img` was copied, the seed written with
`MTOOLS_SKIP_CHECK=1 TZ=UTC mcopy -o -m`, and the image rebuilt by the same
official `unixnu` `bootimg.build` chain the r2 candidate used (imported via
`candidates/bootprogress-20261125/build-full.py` `linux_env`), with the same
board directory, local build config, `soc:sm8250` module, FD and DTB:

```sh
wsl -u root -e bash -lc '/home/wh1stl3/.local/bin/python3.11 \
  /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out/seedfix-display-chain-20261127-r1/driver.py [output-dir]'
```

A second fresh build into `out/seedfix-display-chain-20261127-r1-verify`
produced a byte-identical `boot.img` (`7b0356…`) and `payload.img`
(`46c94d…`).

The driver, `commands.json`, `seedfix-manifest.json`, per-member before/after
extracts and `boot.json` stay in that ignored directory.

## Payload members

All five members were hashed from the FAT image before and after the write
(`mdir -b -s`; `mcopy` extracts). Only the seed changed.

| member | baseline | new |
| --- | --- | --- |
| `unixnu.toml` | `f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578` | same |
| `Payloads/kernel.macho` | `bc6d2d39d5bd119c5cc89623260a8f774c64251d1ab4fdb05daca0f9b5bc9d0f` | same |
| `Payloads/kernel.macho.adt` | `1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457` | same |
| `Payloads/kernel.macho.trustcache` | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` | same |
| `Payloads/scratch-data.img` | `c89592f8…0470` | `baba5f74…87e2` |

The FAT volume serial (`5348-4E47`) and every member timestamp
(`1980-01-01 00:00`) are unchanged; only the seed size differs. Boot arguments
read back from the payload and from the boot image are byte-identical to the
baseline.

## Boot image

- `out/seedfix-display-chain-20261127-r1/boot.img`, 169,951,232 B, SHA-256
  `7b0356125af4e5dd1d22fb316bd6a60ab11c8392a24307a3273248a948050b6f`;
  `payload.img` is 167,772,160 B, SHA-256
  `46c94dc584f45d7e164cc2d0c4a471dde1c7d457ed2621b1db705abaaf2377e1`.
- Slot budget `[package] boot_partition_bytes` = 201,326,592 B; remaining
  31,375,360 B (same as the baseline).
- Header v1, page 4096, kernel address `0x8000`, tags address `0x1e00000`,
  ramdisk 167,772,160 B — unchanged.
- `boot.json` differs from the baseline only in `image_sha256`;
  `kernel_sha256` `4c7586e0…`, `fd_sha256` `e524988b…` and `dtb_sha256`
  `42d36a00…` are identical.
- The boot kernel field is byte-identical to the baseline. Outside the
  ramdisk extent the only differing bytes are the header `id`
  (20 of 32 bytes at 576–607, a SHA-1 over kernel, ramdisk and sizes).
- The boot ramdisk equals the new `payload.img`. Read back from `boot.img`,
  `unixnu.toml` and `Payloads/kernel.macho` equal the baseline members and
  `Payloads/scratch-data.img` equals `baba5f74…87e2`.

## Not verified

No device boot, flash, claim or readback. Data mounting, APFS ownership of the
corrected seed, persistence and bootloader acceptance of this image are
unobserved. The ownership correction itself is only self-checked in its own
record.

## Review

An independent verifier reran the same chain into
`out/verify-seedfix-display-chain-20261127-r1/` and reproduced `boot.img`
(`7b0356…`) and `payload.img` (`46c94d…`) byte for byte. The reviewer verdict
is PASS WITH CONDITIONS (scheme A: no `deep_reviewer` pass). Neither result is
a device observation.
