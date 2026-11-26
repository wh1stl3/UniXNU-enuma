# Data seed: SystemGroup containers (2026-11-27)

`self-checked`, host only. No device access, claim, flash or push. This edits
the scratch Data seed and repacks one boot image; it does not verify Data
mounting, `mobileactivationd` behaviour or persistence at runtime.

## Change

The 2,146,996,224 B APFS seed `out/data-seed-macos-20261119/data.raw.fixed`
(SHA-256 `9a4f85a1a1e88b4ef7a1b4728725d86d0e25ff12160a2ddb9412ba2e732c836b`)
was edited in the macOS 15.8.3 (24H241) guest and repacked with the official
`UniXNU/drivers/DarwinBoot/Test/packed_ramdisk.py`. The volume under
`containers/Shared/SystemGroup` was empty; 34 `systemgroup.com.apple.*`
directories were added, each with `Library/ucrt`:

```text
systemgroup.com.apple.AssetCacheServices.diskCache
systemgroup.com.apple.DeviceActivity
systemgroup.com.apple.ReportMemoryException
systemgroup.com.apple.WiFiAssist
systemgroup.com.apple.appstored
systemgroup.com.apple.bluetooth
systemgroup.com.apple.cfpreferences.managed
systemgroup.com.apple.configurationprofiles
systemgroup.com.apple.coreanalytics
systemgroup.com.apple.dt.previews
systemgroup.com.apple.geod
systemgroup.com.apple.icloud.findmydevice.managed
systemgroup.com.apple.icloud.ifccd
systemgroup.com.apple.icloud.searchpartyd.sharedsettings
systemgroup.com.apple.installcoordinationd
systemgroup.com.apple.logd_helper.FTABHarvest
systemgroup.com.apple.lsd
systemgroup.com.apple.lsd.iconscache
systemgroup.com.apple.lskdrl
systemgroup.com.apple.media.books.managed
systemgroup.com.apple.media.shared.books
systemgroup.com.apple.mobile.installationhelperlogs
systemgroup.com.apple.mobileactivationd
systemgroup.com.apple.mobilegestaltcache
systemgroup.com.apple.mobilestorageproxy
systemgroup.com.apple.nearbyd.datastore
systemgroup.com.apple.nsurlstoragedresources
systemgroup.com.apple.ondemandresources
systemgroup.com.apple.osanalytics
systemgroup.com.apple.pisco.suinfo
systemgroup.com.apple.powerlog
systemgroup.com.apple.regulatory_images
systemgroup.com.apple.sharedpclogging
systemgroup.com.apple.userimagecache
```

`systemgroup.com.apple.mobileactivationd` additionally received
`Library/dcrt` and `Library/internal`. The identifier list and the
`ucrt`/`dcrt`/`internal` names come from the nuwa record
(`nuwa/worktree-display-dsp/docs/nuwa-systemgroup-seed-20261122.md` and its
`apply.log`).

## Ownership convention

The nuwa `apply.log` measured convention is reused:

- group directory `0:0 0755`;
- `Library` and every directory below it (including `ucrt`, `dcrt`,
  `internal`) `501:501 0755`.

The basis in that log is that `mobileactivationd` runs as `mobile` (501) and
must write under `Library`. This is the nuwa lab convention, not a
donor-parity measurement of a populated SystemGroup.

## Guest execution

WSL `sshpass` logged in as `wh1stl3` to the macOS guest (`sw_vers` 15.8.3,
24H241). The raw image was pushed and its SHA-256 matched the local source
before attachment. `hdiutil attach -owners on` produced `/dev/disk6` /
`/dev/disk7s1` at the mount point; `diskutil info` reported
`mount_uuid=62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F` and `owners_before=Enabled`.
`containers/Shared/SystemGroup` existed as an empty directory (0 entries).

An inventory (`type`, mode, uid/gid, flags, regular-file SHA-256, symlink
target) was written before the edit: 230 entries. After creating the 104
directories (34 group directories, 34 `Library`, 34 `Library/ucrt`,
`Library/dcrt`, `Library/internal`) the volume was detached and packed by the
official tool. The packed seed was expanded to a new raw, checked with
`fsck_apfs -n` (volume `62F1BC9E…` and container both "appears to be OK"),
attached read-only, and inventoried again.

Read-back diff:

```text
entries 230 -> 336; added 104 target + 2 .fseventsd mount artifacts;
removed 0; existing changed 0; ownership/mode checks passed
```

Every added target directory matched `0:0 0755` or `501:501 0755` as above.
The two extra additions are `.fseventsd/00000000007f7347` and
`00000000007f7348`, log files created by macOS while the image was mounted
read-write; the pre-existing `.fseventsd/fseventsd-uuid` and the other
`.fseventsd` entries were unchanged. They are APFS mount side effects, not
target content, and they remain in the packed image.

`apply.log` (guest transcript) and `diff.log` are in the ignored
`out/data-seed-systemgroup-20261127/`. The first diff run stopped because of
the two `.fseventsd` additions; the classifier was changed to report them
separately and rerun, and `diff.log` is that successful run.

## Seed identity

| Field | Value |
| --- | --- |
| file | `out/data-seed-systemgroup-20261127/data.systemgroup.dbr`, 1,847,472 B |
| SHA-256 | `bba9e4f55aec68bc22a102d69011d5d11cd5c8009ce71034537cfefae3910008` |
| format | `DBRDISK1` v1, page 4096, 9 extents |
| logical | 2,146,996,224 B (524,169 × 4096) |
| raw file | `out/data-seed-systemgroup-20261127/data.raw.systemgroup`, 2,146,996,224 B |
| raw SHA-256 | `72b56b6305fe83938a904a1a0e03e1b3a99d36b9453b75aebb7e630ce67c7687` |
| `NXSB` | block size 4096, block count 524,169, container UUID `1BB8501A-9FA7-4616-B1B6-F64C245E8224` |
| volume | UUID `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`, 13 APSB pages all carrying it |
| non-zero pages | 451 (was 279) |

Re-verified on the Windows host: the packed file's stored plain SHA-256 equals
the pulled raw SHA-256, expansion is byte-identical to the pulled raw, `NXSB`
and the container UUID are unchanged, and the volume UUID is unchanged. The
encoded size grew by 622,576 B and the non-zero page count by 172; that is the
added directories plus APFS mount/journal metadata, not a content claim.

## Boot image (single variable)

Baseline: `out/seedfix-display-chain-20261127-r1/boot.img`, 169,951,232 B,
SHA-256 `7b0356125af4e5dd1d22fb316bd6a60ab11c8392a24307a3273248a948050b6f`.
Output: `out/seedfix-systemgroup-20261127-r1/boot.img`, 169,951,232 B,
SHA-256 `7ba51e3e6973f159cb0212f9a37e5a2635a646ae2e38cce47332b9fe2ca3485c`
(new `payload.img` 167,772,160 B
`ce33e865d8a89deaf16fd3ead14b190862181455d5ec84a880ef0fe697b570a0`).
The kernel, ADT, trustcache, `unixnu.toml` (all boot arguments), UEFI FD
(`e524988b…`) and DTB (`42d36a00…`) are copied unchanged; no kernel or
firmware build ran.

| member | baseline | new |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…` | same |
| `Payloads/kernel.macho` | `bc6d2d39…` | same |
| `Payloads/kernel.macho.adt` | `1fb896cf…` | same |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…` | same |
| `Payloads/scratch-data.img` | `baba5f74…87e2` | `bba9e4f5…1008` |

The FAT member list, volume serial and 1980-01-01 member timestamps are
unchanged; only the seed member differs. The boot header fields, kernel
bytes, `boot.json` FD/DTB/kernel/address/ramdisk fields and the 31,375,360 B
slot remainder equal the baseline; the ramdisk extent is the new payload, and
outside it the only differing bytes are 20 bytes inside the 32-byte header
`id` field (offsets 576–607; differing bytes at 576–595). The embedded
`Payloads/scratch-data.img` extracts to the new seed.
A second fresh build reproduced the same `boot.img` SHA-256 and payload hash.

## Not verified

- No device boot, flash, claim or readback: `mobileactivationd` SIGTRAP is
  not shown to be fixed, and Data mounting at runtime is unobserved.
- Directory ownership is the nuwa lab convention; donor SystemGroup child
  ownership/mode and ACL/metadata parity were not measured.
- Mount side effects beyond the two `.fseventsd` files (e.g. APFS journal
  bytes) are not enumerated; the diff covers directory entries, file bytes,
  modes, owners, flags and symlink targets only.
- `keybags/` was not touched.
