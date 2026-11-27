# Data seed r2: remaining Data skeleton directories (2026-11-27)

`self-checked`, host only. No device access, claim, flash or push. This edits
the scratch Data seed and repacks one boot image; it does not verify Data
mounting, `mobileactivationd` behaviour, SpringBoard or persistence at
runtime.

## Change

Base: `out/data-seed-systemgroup-20261127/data.systemgroup.dbr`, 1,847,472 B,
SHA-256 `bba9e4f5…1008`, raw `data.raw.systemgroup`, 2,146,996,224 B,
SHA-256 `72b56b63…7687` (the SystemGroup r1 seed).

The raw APFS image was edited in the same macOS 15.8.3 (24H241) guest and
repacked with the official `UniXNU/drivers/DarwinBoot/Test/packed_ramdisk.py`.

### Directories added

37 directories were created. The parent chain is included where it did not
exist (`db/dslocal/...`, `mobile/Containers/...`); `containers/Data/System`
already existed and only its metadata was checked.

```text
0:0 0755
  Library
  PersonaVolumes
  preboot
  local
  lock
  spool
  dmd
  db/dslocal
  db/dslocal/nodes
  db/dslocal/nodes/Default
  db/dslocal/nodes/Default/groups
  db/dslocal/nodes/Default/config
  db/uuidtext
  db/com.apple.xpc.launchd/disabled
  db/com.apple.xpc.launchd/log
  db/com.apple.xpc.launchd/system
  db/com.apple.xpc.launchd/user
  containers/Bundle/Application
  containers/Data/Application
  containers/Data/InternalDaemon
  containers/Data/PluginKitPlugin
  containers/Data/System        (pre-existing)
  containers/Data/SystemGroup
  containers/Data/Temp
0:0 0700
  db/dslocal/nodes/Default/users
  keybags/backup
501:501 0755
  mobile/Containers
  mobile/Containers/Data
  mobile/Containers/Data/Application
  mobile/Containers/Data/InternalDaemon
  mobile/Containers/Data/PluginKitPlugin
  mobile/Containers/Shared
  mobile/Containers/Shared/AppGroup
  mobile/Documents
  containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches
  containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches
  mobile/Library/Caches/com.apple.LaunchServices
  mobile/Library/Caches/com.apple.IconsCache
```

`mobile`, `mobile/Library` (0711) and `mobile/Library/Caches` (0700) were not
touched. The existing `keybags` directory was `0:0 0755` and was changed to
`0:0 0700`; no other pre-existing mode or owner was changed.

### SpringBoard preferences

`mobile/Library/Preferences/com.apple.springboard.plist` (501:501, mode 0644
before and after) had three keys appended with value `True`:

```text
SBDisableAutoDim
SBDontDimOrLockOnAC
SBDisableIdleSleep
```

The original file had only `BKNoWatchdogs`,
`FBLaunchWatchdogExceptions` and `MCForceShowCloudConfigurationUI`; the three
keys were absent. Other keys and values were preserved by a `plistlib`
round-trip (binary plist). This is the `--no-auto-dim` set from the official
`UniXNU/scripts/seed-data-skip-setup.py:18-20,78`, which cites
`UniXNU-qemu build-os-root.py`.

## Guest execution

WSL `sshpass` (password not written to the repository) logged in as
`wh1stl3` to the macOS guest (`sw_vers` 15.8.3, 24H241). The 2,146,996,224 B
raw was copied in, its SHA-256 matched `72b56b63…7687` before attachment, and
`hdiutil attach -owners on` reported `Owners: Enabled`,
`mount_uuid=62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`.

An inventory (`type`, mode, uid/gid, flags, regular-file SHA-256, xattrs,
symlink target) was taken before and after. The volume was detached, packed,
expanded to a fresh raw, checked with `fsck_apfs -n`, attached read-only and
inventoried again.

```text
entries 336 -> 375; added 37 target + 2 .fseventsd mount artifacts;
removed 0; changed keybags and com.apple.springboard.plist;
ownership/mode checks passed
```

`fsck_apfs -n` reported both the volume (`62F1BC9E…4B4F`) and the container
"appears to be OK", exit 0. The read-back mount reported the same volume UUID.
The two extra entries are `.fseventsd/00000000008083d1` and
`…/00000000008083d2`, created by macOS when the image was mounted read-write;
the nine pre-existing `.fseventsd` entries were unchanged.

`apply.log` (guest transcript), `before.json`, `after.json`, `plist.json` and
`pack.json` are in the ignored `out/data-seed-systemgroup-r2-20261127/`.

## Seed identity

| Field | Value |
| --- | --- |
| file | `out/data-seed-systemgroup-r2-20261127/data.systemgroup-r2.dbr`, 2,080,944 B |
| SHA-256 | `5df2cc5ee9a1bf01f67a12864bf30793d85917b527c7bd31ad96f22a76fe756a` |
| format | `DBRDISK1` v1, page 4096, 9 extents |
| logical | 2,146,996,224 B (524,169 × 4096) |
| raw file | `out/data-seed-systemgroup-r2-20261127/data.raw.r2`, 2,146,996,224 B |
| raw SHA-256 | `9ee6368ad9ec2efda3b951edd7122ea43b8dea21d3d52b6242411e53ebf85bb9` |
| `NXSB` | block size 4096, block count 524,169, container UUID `1BB8501A-9FA7-4616-B1B6-F64C245E8224` |
| volume | UUID `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`, 16 APSB blocks all carrying it |
| non-zero pages | 508 (was 451) |

Re-verified on the Windows side with WSL Python 3.11: the packed file's
`encoded_sha256` equals the file SHA-256, `regions()` gives 9 extents,
expansion is byte-identical to the pulled raw (`cmp` exit 0), `NXSB` and the
container UUID are unchanged, and all 16 APSB blocks carry the same binary
volume UUID. The encoded size grew by 233,472 B and the non-zero page count by
57; that is the added directories plus APFS mount/journal metadata, not a
content claim.

## Boot image (single variable)

Baseline: `out/seedfix-systemgroup-20261127-r1/boot.img`, 169,951,232 B,
SHA-256 `7ba51e3e6973f159cb0212f9a37e5a2635a646ae2e38cce47332b9fe2ca3485c`;
payload `ce33e865d8a89deaf16fd3ead14b190862181455d5ec84a880ef0fe697b570a0`.

Output: `out/seedfix-systemgroup-20261127-r2/boot.img`, 169,951,232 B,
SHA-256 `e3f86704b44e2d451f4a0912bcf78593091505212870bb31064929980f3812bc`;
payload `1b09a23f69a6f5eb92106c2a5f4b7400c07cef93fd5e62e5fab3ddbdc68da30e`.
Only `Payloads/scratch-data.img` was replaced. The kernel, ADT, trustcache,
`unixnu.toml` (all boot arguments), UEFI FD (`e524988b…`) and DTB
(`42d36a00…`) are copied unchanged; no kernel or firmware build ran.

| member | baseline | new |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…` | same |
| `Payloads/kernel.macho` | `bc6d2d39…` | same |
| `Payloads/kernel.macho.adt` | `1fb896cf…` | same |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…` | same |
| `Payloads/scratch-data.img` | `bba9e4f5…1008` | `5df2cc5e…756a` |

The FAT member list, volume serial and 1980-01-01 member timestamps are
unchanged. The boot header fields, kernel bytes, `boot.json`
FD/DTB/kernel/address fields and the 31,375,360 B slot remainder equal the
baseline; outside the ramdisk extent the only differing bytes are 20 bytes
inside the 32-byte header `id` field. The embedded
`Payloads/scratch-data.img` extracts to the new `.dbr`.

A second fresh build into `out/seedfix-systemgroup-20261127-r2-verify`
produced byte-identical `boot.img` and `payload.img`; the manifests are equal
except for the output path.

## Provenance of the directory list

The list is the A-grade intersection assembled by the parent round:

- **merlinx repository spec**: `Dracen-W/UniXNU-merlinx@fb616afa1231b0ad2b6a6f4832a299b76b64031c`
  `data-seed.json` (directories and modes), as mirrored in
  `nuwa/worktree-display-dsp/out/merlinx-spec-20261124/data-seed.json` and
  analysed in `nuwa/worktree-display-dsp/docs/nuwa-seed-diff-merlinx-20261124.md:25-67`.
  This is a repository specification, **not a device read-back**; the file says
  it derives from `johnpanos/UniXNU-fajita`.
- **official QEMU fixture**: `UniXNU/scripts/prepare-offline-data.py:21-32`
  (pinned base `693f5d9c…`) creates `db/dslocal/nodes/Default/{users,groups,config}`,
  `containers/Data/{System,Application}`, `PersonaVolumes`, `preboot`,
  `Library`, `keybags/backup`, `mobile/Containers`, `mobile/Documents` and
  related parents as empty directories. The script marks the fixture
  `qemu_only: true`.
- **nuwa recipe / measured log**: `nuwa/worktree-display-dsp/docs/nuwa-seed-containers-20261124.md:71-82`
  records eight of these directories created on a nuwa seed with
  `0755` and `0:0` or `501:501`; `nuwa-systemgroup-seed-20261122.md` supplies
  the SystemGroup convention already used by the r1 seed.

Ownership and modes follow the parent's stated rules, not merlinx wholesale:
merlinx's `Keychains 64:0`, `run 0755`, `mobile 0755` and the two
`SystemGroup/.../Library` directories at `0:0` were **not** copied. The two
new `Library/Caches` directories are `501:501`, matching the existing
`Library` directories above them.

## Explicitly not added

`db/com.apple.xpc.launchd/disabled.plist` / `disabled.501.plist`,
`staged_system_apps`, any `<UUID>` container or metadata plist,
`systembag.kb`, and the LaunchServices `csstore` were not created. Nothing
inside `keybags/` was read, added or removed; only the `keybags` directory
mode changed to 0700.

## Not verified

- No device boot, flash, claim or readback: Data mounting, the
  `mobileactivationd` SIGTRAP, SpringBoard startup and persistence are
  unobserved.
- The merlinx directory list is a repository specification, not a populated
  device volume; the QEMU fixture is explicitly QEMU-only. Neither establishes
  runtime need or correctness for enuma.
- Directory ACLs, xattrs, APFS flags and timestamps were compared only through
  the inventory fields listed above; file contents other than the one plist
  were not compared and were not intended to change.
- Mount side effects beyond the two `.fseventsd` files (e.g. APFS journal
  bytes) are not enumerated.
- The three SpringBoard booleans are host-written and read back; their effect
  on display sleep or idle sleep on this board is not observed.

## Independent verification

An independent verifier repeated the build from the recorded inputs (not from
the r2 outputs) and reports PASS:

- the seed rebuild is byte-identical to `data.systemgroup-r2.dbr`
  (2,080,944 B, SHA-256 `5df2cc5e…756a`), the expanded raw matches (`cmp`
  exit 0) and the boot rebuild is byte-identical to `boot.img`
  (`e3f86704…12bc`);
- all 37 added directories carry the recorded owner:group and mode (23 at
  `0:0 0755`, 12 at `501:501 0755`, `db/dslocal/nodes/Default/users` and
  `keybags/backup` at `0:0 0700`), and `keybags` itself is `0:0 0700`;
- `mobile/Library/Preferences/com.apple.springboard.plist` is still
  `501:501 0644`, the three appended keys `SBDisableAutoDim`,
  `SBDontDimOrLockOnAC` and `SBDisableIdleSleep` read back `True`, and the
  original `BKNoWatchdogs`, `FBLaunchWatchdogExceptions` and
  `MCForceShowCloudConfigurationUI` are preserved;
- the volume UUID is unchanged
  (`62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`) and `fsck_apfs -n` exits 0;
- the device-record gate reports 30 structured areas checked and exits 0.

The verifier did not boot or flash the image. Runtime Data mount,
`mobileactivationd`, SpringBoard and persistence remain unverified.
