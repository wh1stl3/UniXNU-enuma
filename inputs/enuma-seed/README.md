# enuma r3 Data seed

The required payload input remains at
`out/data-seed-systemgroup-r3-20261127/data.systemgroup-r3.dbr`; it has not
been moved into this directory. It is an APFS image containing files copied
from the iPadOS OS image, so the project rule requiring Apple components and
images to remain under `out/` blocks that move. This directory contains only
the provenance record.

| Property | Value |
| --- | --- |
| Original and current path | `out/data-seed-systemgroup-r3-20261127/data.systemgroup-r3.dbr` |
| Size | 2,211,984 bytes |
| SHA-256 | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` |
| Format | `DBRDISK1` v1, 7 extents; 2,146,996,224 bytes expanded |
| Expanded SHA-256 | `ccfc5443632457621f99c5149c33ebdbf74a5aaf9645d70c494cba21eeb76b45` |

On 2026-11-19, the seed was generated in a macOS 15 VM from the iPadOS
21H461 OS image `044-76040-038.dmg` (SHA-256
`3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d`),
using `UniXNU/scripts/make-data-seed.py` from UniXNU commit
`693f5d9cae8a408dd18b39f3f9fdc4228c934241`. The 3 GiB APFS container was
shrunk to 2,146,996,224 bytes and repacked; the resulting original seed was
1,142,976 bytes with SHA-256
`c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470`.
See [the generation record](../../docs/data-seed-20261119-generation.md).

On 2026-11-27, the seed was modified in a macOS 15.8.3 VM and repacked with
the official `packed_ramdisk.py`. The successive edits added SystemGroup and
Data skeleton directories, modified SpringBoard preferences and added eight
more SystemGroup directories. APFS mount and journal metadata also changed.
The [r1](../../docs/seed-systemgroup-20261127.md),
[r2](../../docs/seed-systemgroup-expand-20261127.md) and
[r3](../../docs/seed-systemgroup-r3-20261127.md) records contain the changes,
intermediate identities and verification boundaries.

The current `profiles/enuma` payload requires these exact bytes. Its other
declared inputs do not provide the original OS image and VM-created APFS
state, and a fresh seed has different APFS UUIDs and transaction metadata.
They therefore cannot reconstruct the pinned r3 bytes. This seed is an
input, not a historical boot or prelink image used for comparison; retaining
it does not establish persistent Data or device runtime behavior.
