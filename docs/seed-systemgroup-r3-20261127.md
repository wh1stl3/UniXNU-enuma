# Data seed r3: eight missing SystemGroup directories (2026-11-27)

`self-checked`, host only. No device access, claim, flash or push. This edits
only the scratch Data seed and repacks one boot image with the same kernel; it
does not verify Data mounting, launchd, `mobileactivationd`, SpringBoard or
persistence at runtime.

## Change

Base: `out/data-seed-systemgroup-r2-20261127/data.systemgroup-r2.dbr`,
2,080,944 B, SHA-256 `5df2cc5e…756a`; raw `data.raw.r2`, 2,146,996,224 B,
SHA-256 `9ee6368a…5bb9`; r2 boot image `e3f86704…12bc`.

The raw APFS image was edited in the same macOS 15.8.3 (24H241) guest and
repacked with the official `UniXNU/drivers/DarwinBoot/Test/packed_ramdisk.py`.
No kernel, firmware or boot-argument change was made.

### Directories added

16 directories under `containers/Shared/SystemGroup/`:

```text
0:0 0755     the group directory
501:501 0755 <group>/Library
```

| # | group directory |
| --- | --- |
| 1 | `systemgroup.com.apple.Diagnostics` |
| 2 | `systemgroup.com.apple.DiagnosticsKit` |
| 3 | `systemgroup.com.apple.VideoSubscriberAccount` |
| 4 | `systemgroup.com.apple.applicensedelivery` |
| 5 | `systemgroup.com.apple.codecoveragedata` |
| 6 | `systemgroup.com.apple.ContainerManagerTest.fixed` |
| 7 | `systemgroup.com.apple.icloud.fmipcore.MockingContainer` |
| 8 | `systemgroup.com.apple.itunesu.shared` |

The owner/mode convention is the one already used by the 34 existing group
directories: group `0:0 0755`, `Library` `501:501 0755`.

### Provenance and boundaries

The eight identifiers are the parent round's set reported as referenced by the
21H461 donor from a cross-repository and image search. That search and its hit
locations are not present in this repository, so this round reproduces the
eight names but does not re-derive the per-name citations; it is not a device
read-back or a populated-Data measurement.

Only `<group>/Library` was created. No `ucrt`, `dcrt`, `internal` or other
child was guessed for the new groups. The existing 34 groups keep their
`Library/ucrt`; `systemgroup.com.apple.mobileactivationd` keeps its existing
`Library/dcrt` and `Library/internal`. `Library/uik`,
`activation_records`, `splunk` and `RegulatoryImages` under
`mobileactivationd` were not added because their positions are unproven.
Metadata plists, UUID containers, `systembag.kb`, `disabled*.plist` and the
existing 34 directory trees were left untouched.

## Guest execution

WSL `sshpass` logged in as `wh1stl3` to the macOS guest (`sw_vers` 15.8.3,
24H241). An APFS clone of the r2 raw was made on the guest; its SHA-256 matched
`9ee6368a…5bb9` before attachment. `hdiutil attach -owners on` reported
`owners_before=Enabled` and `mount_uuid=62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`.
All 16 directories were created (`created=16 existing=0`) and every one
reported the requested `uid:gid mode` in the same transcript.

The volume was detached and packed by the official tool, expanded to a fresh
raw, checked with `fsck_apfs -n` (volume `62F1BC9E…4B4F` and the container both
"appears to be OK", exit 0), attached read-only, and inventoried again.

Read-back diff:

```text
entries 375 -> 393; added 16 target + 2 .fseventsd mount artifacts;
removed 0; changed 0; ownership/mode checks passed
```

The two new entries are `.fseventsd/000000000080af77` and
`000000000080af78`, created by macOS while the image was mounted read-write.
The 12 pre-existing `.fseventsd` entries (including the directory itself)
were unchanged and remain in the packed image. No other pre-existing entry
changed.

`apply.log`, `before.json` and `after.json` are in the ignored
`out/data-seed-systemgroup-r3-20261127/`.

## Seed identity

| Field | Value |
| --- | --- |
| file | `out/data-seed-systemgroup-r3-20261127/data.systemgroup-r3.dbr`, 2,211,984 B |
| SHA-256 | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` |
| format | `DBRDISK1` v1, page 4096, **7 extents** |
| logical | 2,146,996,224 B (524,169 × 4096) |
| raw file | `out/data-seed-systemgroup-r3-20261127/data.raw.r3`, 2,146,996,224 B |
| raw SHA-256 | `ccfc5443632457621f99c5149c33ebdbf74a5aaf9645d70c494cba21eeb76b45` |
| `NXSB` | block size 4096, block count 524,169, container UUID `1BB8501A-9FA7-4616-B1B6-F64C245E8224` |
| volume | UUID `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`; all 18 APSB blocks carry it |
| non-zero pages | 540 (was 508) |

The official packer merges contiguous non-zero runs, so the r2 nine extents
become seven after the edit. That is an encoding change, not a content change:
the logical size is unchanged, and an independent host expansion of the new
`.dbr` is byte-identical to the pulled readback raw (`cmp` exit 0). No manual
extent split was inserted. The encoded size grew by 131,040 B and the non-zero
page count by 32, consistent with the added directories plus APFS mount and
journal metadata, not a content claim.

An independent host parse of the packed APFS tree resolved all 16 new paths
with the recorded owner/group and `0755` directory mode, found all 42
`SystemGroup` children (34 old + 8 new), and found no r2 directory record
missing. `verify_seed_r3.py` and `pack.json` are in the ignored seed directory.

## Boot image (single variable)

Baseline: `out/seedfix-systemgroup-20261127-r2/boot.img`, 169,951,232 B,
SHA-256 `e3f86704b44e2d451f4a0912bcf78593091505212870bb31064929980f3812bc`;
payload `1b09a23f69a6f5eb92106c2a5f4b7400c07cef93fd5e62e5fab3ddbdc68da30e`.

Output: `out/seedfix-systemgroup-20261127-r3/boot.img`, 169,951,232 B,
SHA-256 `a37ca084bb00647d6fd80f80c168320e59863876868ffe53d6ad7f2e71b3e3a9`;
payload 167,772,160 B,
`c97f691c120a2f711de2ac866d40d2bdf6bab0688afb6ca0c72dca63f4e7f412`.
Only `Payloads/scratch-data.img` was replaced; the kernel, ADT, trustcache,
`unixnu.toml` (all boot arguments), UEFI FD (`e524988b…`) and DTB
(`42d36a00…`) were copied unchanged; no kernel or firmware build ran.

| member | baseline | new |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…` | same |
| `Payloads/kernel.macho` | `bc6d2d39…` | same |
| `Payloads/kernel.macho.adt` | `1fb896cf…` | same |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…` | same |
| `Payloads/scratch-data.img` | `5df2cc5e…756a` | `2cf7601d…35e2` |

The FAT member list and the boot report fields (`kernel_sha256`,
`ramdisk_bytes`, header version/addresses, FD and DTB hashes) equal the
baseline. Outside the ramdisk extent the only differing bytes are 20 bytes
inside the 32-byte header `id` field. The slot remainder is 31,375,360 B
under a 201,326,592 B `boot_b`. A second fresh build into
`out/seedfix-systemgroup-20261127-r3-verify` produced a byte-identical
`boot.img` (`a37ca084…e3a9`).

## Not verified

- No device boot, flash, claim or readback: Data mounting, launchd,
  `mobileactivationd` SIGTRAP, SpringBoard and persistence are unobserved.
- The eight names come from a parent round's report of 21H461 references,
  not from a populated device or a per-name source citation reproduced here;
  runtime need for these directories remains unproven.
- APFS mount side effects beyond the two `.fseventsd` files (e.g. journal
  bytes) are not enumerated; the diff covers directory entries, file bytes,
  modes, owners, flags and symlink targets only.
- The extent count changed 9 → 7 as a lossless repack consequence; no claim
  is made that the DBR extent layout itself is stable across repacks.

## Record gate

`WSL Ubuntu-22.04 Python 3.11.18, from UniXNU/`:
`python3 -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma
--base origin/feat/step10-ramblock-probe` — exit 0, "enuma: 30 structured
areas checked".
