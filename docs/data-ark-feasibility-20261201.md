# DataArk feasibility (2026-12-01)

Initial assessment was source and record inspection only. The later isolated
metadata matcher below is host-tested only; no kernel or boot image build,
device access or runtime observation.

The pinned donor is iPad7,1 iPadOS 17.7.11 build 21H461
(`board.toml:52-57`). The proposed plist strings are therefore
`-BuildVersion` = `21H461` and `-ProductVersion` = `17.7.11`.
The reference nuwa template stores both as plist strings with the leading
hyphens in the keys. The enuma daemon's format and equality comparison have
not been independently analyzed. Version equality skipping migration is a
nuwa 20H392 observation, not established for enuma 21H461.

The requested nuwa reference is an analysis reference only, not an imported
asset. Its `NuwaContainerArk.h:420-459` scans the mounted Data root's
`containers/Data/System`, at most 16 directory entries, and applies the write
only after exactly one matching directory and a second metadata check.
`NuwaContainerUcrt.h:6,96-145,155-205` reads
`.com.apple.mobile_container_manager.metadata.plist` without following links,
checks mount and type, and matches the binary plist's
`MCMMetadataIdentifier`; it does not call MCM. `NuwaContainerBplist.h:368-390`
requires exactly one string identifier. On failure the ARK result records an
error; `NuwaContainerSnapshot.h:323-332,379-387` serializes its own one-shot
snapshot and publishes the result. Its claim does not exclude other writers.

The reference `NuwaContainerArk.h:83-175,225-369,372-416` creates missing
`Library` and `internal` at 501:501/0755, leaves existing directory attributes
unchanged, and creates a 501:501/0600 file exclusively or truncates an existing
file only after comparing the held and opened vnodes and mounts. It writes
the six-key XML, checks and sets file attributes, fsyncs and closes. Partial
updates and truncation failures can leave an incomplete file; errors are
reported, not converted into successful writes. Its capture is called by
`nuwa_data_mount.c:563-588` after mount verification and before initproc exec
(`patches/xnu/8796-nuwa-r14-data-mount.patch:7-9,33-40`).

On enuma the scratch Data seed is APFS over RamBlock and is intended to mount
read-write at `/private/var`; the source and runtime limits are recorded in
`docs/data-mount-flags-20261123.md:7-37`. VFS operations would address that
mount, but a particular call must prove the actual device and mount, not just
assume RAM backing. STORE access and persistence are not implied. The existing
`patches/xnu/enuma-r10-vnode-space-probe.patch:10-39,56-75` is a read-only
VFS example, not a file writer; `enuma-r11-keystore-probe.patch:6-15` and
`package/EnumaKeyStoreProbe.cpp:55-75` publish an IOKit service, not files.
No enuma runtime metadata parser or DataArk writer was found in the inspected
tracked C/C++/patch/script files.

The seed contains `containers/Data/System`, but its presence alone does not
establish a matching metadata file or UUID (`docs/seed-systemgroup-expand-20261127.md:17-21`).
The enuma observation records MCM UUIDs as random v4 and the static seed
SystemGroup approach as disproved (`docs/crash-keystore-observation-20261128.md:19-24`).
The nuwa one-shot is before userspace; the enuma evidence does not show that
its system container exists at that point. A later trigger would need a
specified enuma call site and ordering relative to MCM creation and daemon
reading, plus writer-concurrency and mount-identity review. The nuwa binary's
NULL system-container lookup is not proof of the enuma identifier mapping
(`nuwa-ucrt-container-fix-20261129.md:254-271`).

No enuma boot candidate, switch, pass1/pass2 images or build hashes are
claimed. A boot-chain/concurrency brief naming the enuma repository,
branch, file and symbol and a deep review are needed for a justified
implementation. The six-key template also asserts Activated and migration
completion without proving either; wrong identity or truncating a live plist
can corrupt another container or lose activation data. An error-only return
does not undo partial writes, and scratch RAM state is not persistent.

## Isolated metadata matching component

`package/EnumaDataArkMetadata.c` and `.h` provide a standalone binary-plist
identifier matcher. A dictionary with exactly one string
`MCMMetadataIdentifier` equal to `com.apple.mobileactivationd` returns 1;
a different string returns 0; malformed input, missing/duplicate key or a
non-string identifier returns -1. It has no VFS, mount, concurrency or startup
calls and is not linked to a kernel. A bounded caller must provide the complete
metadata bytes and treat -1 as an error, not as a non-match.

`scripts/tests/test_enuma_data_ark_metadata.py` uses Python `plistlib` fixtures
and a host-built shared library to exercise exact and nonmatching values,
extended dictionaries, Unicode keys, malformed/truncated input and duplicate
identifier keys. This is not a target compile or actual MCM fixture. No
runtime scan, re-verification, write, log or `XNU_ENUMA_DATA_ARK` switch has
been implemented.

The enuma source anchor is the call to `native_owner_data_prepare` in the
`load_init_program` hunk of read-only
`UniXNU/patches/xnu/offline-owner-systemos-mount.patch:284-291`, not the
keystore hook in `bsd_init.c`. Data mount failure currently panics before any
subsequent hook. A future independent candidate must not change that existing
failure behavior, must verify the selected Data mount is the scratch RAM
device, and must log and skip its own failures. Its startup-chain and
concurrency diff requires `deep_reviewer` review.
