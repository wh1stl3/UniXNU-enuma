# DataArk feasibility (2026-12-01)

## 用户提供的单帧转录（2026-12-01）

用户提供 `media/ark_85.jpg` 的逐字符转录如下；记录者未独立核读照片，
无录像，无法判断等待是否持续、事件先后或后续状态：

```text
UniXNU enuma | up=145.741s diag+129.902s | detail=SB/owner F17-20 snap=S7@136.667s
BB seq(last16): D1 D2 DD DE
DISPLAY VALIDATE enter=1 accept=1 reject=0
DISPLAY PREPARE enter=1 false=0
CRASH exit=7 crash=2 ovf=0 gen=253 table-drop=0
PROC census (one-shot): enuma-ps: n=119
mobileactivationd p=6a r=5 s=5 n=2:5 pc=100715ac0 lr=100715ac0 e=2 x=1 c=1
EXIT (msgbuf): enuma-exit; pid=54 st=0 sig=0 comm=mtmergeprops
SB SpringBoard first gen=11 age=1069ms sample_up=144.672s fresh cache_slide=16f74000
LS lsd g=b fresh r=11 incomplete-no-hit checked=2 fail=0 tr8=1 tr24=1 age=1069ms @144.672s
ARK wait=85 scan=4 parsed=4 state=unique tgt=488E3EF9 plist=yes rn=0 rd=new write=ok
STK0 s=S7 SpringBoard p5 id=11 tid=f4 ULOCK op=02 obj=20b7f8878
OWN0 s=S7 hint=2 sys=-47 S=0 R=1 dst=- local=- rcv=00007a03 msgid=-
owner=resolved s=S7 src=ull-cache p5/11 tid=400 WAIT same=7 slide=16f74000
OWNER0 s=S7 PC=1e26f4b58 LR=1e26f8224 e=0 F17:1a6529c9c 1a652acc0 1a65068f8 1a6507374
STK1 p0 id=0 no upstream edge
wait1 state=unavailable
rel=none reason=no-upstream
OWNER1 s=S7 deep-stack=not-applicable
STK2 p0 id=0 no upstream edge
wait2 state=unavailable
rel=none reason=no-upstream
OWNER2 s=S7 deep-stack=not-applicable
```

面板报告唯一匹配、rename 成功且目标回读为新内容；`plist=yes` 为写前
存在状态。`wait=85` 是该记录的等待读数、`scan=4 parsed=4` 是该次扫描
的计数，不证明容器恰在 85 秒创建。SB 的 `S7@136.667s` 是冻结样本，
不是 `up=145.741s` 时实时栈；`ull-cache` owner 不证明当下仍持锁。
LS 采样为 `incomplete-no-hit`，不能排除未采到的线程或 selector。
单帧不证明 activation、迁移成功或崩溃修复，也不证明 XPC 对端、
等待因果、运行连续性或持久化；阶段不提升。镜像身份、设备操作及
审验记录本次未提供，不作推断。本次记录未接设备；`self-checked`。

Initial assessment was source and record inspection only. The later candidate
below was host-built and self-checked only before the reported frame above.

## Separate rename and readback status

The fixed row now displays
`ARK wait=<s> scan=<n> parsed=<n> state=<state> tgt=<prefix|none> plist=<yes|no|na> rn=<0|err|na> rd=<new|old|unknown|na> write=<ok|partial|fail|na>`.
`rn=0` or `rn=err` records the actual `vn_rename` return; failures in
lookup or authorization before that call use `rn=na`. `rd=new` matches the
requested bytes; otherwise `rd=old` matches a readable pre-operation snapshot.
Unreadable data or data matching neither is `rd=unknown`. Before readback,
`rd=na`. The log reports both fields and the numeric error separately.

Only `rn=0 rd=new` gives `write=ok`; `rn=err rd=new` gives
`write=partial`. The latter can mean the filesystem rename completed but
post-rename attribute processing failed; it can also mean the original target
already had the requested bytes. Other attempted outcomes are `write=fail`;
without an attempt the field is `na`. Neither `ok` nor `partial` proves the
daemon adopted the file, activation succeeded, or migration succeeded.
No rename retry, backup or cleanup is added; temporary leftovers remain.

`scripts/tests/test_enuma_data_ark_writer.py` compiles the actual `ark_write`
body with a mocked VFS and exercises nine outcome scenarios, including both
ways to reach `rn=err rd=new`, concurrent replacement after successful
rename, pre-rename failure, fsync failure, and `O_EXCL` collision with
unchanged original and no retry. The panel test stresses snapshot publication.
These host mocks do not validate kernel VFS/APFS behavior.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-rn-rd-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-rn-rd-20261201-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-rn-rd-20261201-b 1
cmp out/data-ark-rn-rd-20261201-a/boot.img out/data-ark-rn-rd-20261201-b/boot.img
python3.11 -B scripts/tests/test_enuma_data_ark_writer.py
python3.11 -B scripts/tests/test_enuma_data_ark_metadata.py
```

All builds and `cmp`, nine mocked writer scenarios, the panel stress test and
five metadata tests returned 0 (`self-checked`). Off boot SHA-256
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both on boots SHA-256
`964380973675030c83fb588711347da93458a78711e36f81dfffceb7f0de8bf2`.
The seed pins are unchanged. No device VFS operation was performed.
Boot-UUID initialization and the existing rename namei/compound-VFS
contract still require deep review, and the final builds and tests require
independent verifier reruns before deployment.

## Historical temp-rename candidate without unlink

The previous uncommitted experiment checked a temporary name's vnode and
then unlinked by name, allowing a concurrent replacement to be removed.
Per user decision, this candidate performs no explicit unlink or backup.
Temporary files can remain after an error; the user accepts this because
scratch Data is reloaded from seed at boot. Atomic rename can replace an
existing target; it is not a backup.

The temporary name is `data_ark.plist.tmp.<bootid>` when XNU's
`bootsessionuuid_string` is a syntactically valid UUID; otherwise it uses
an incrementing counter local to this boot. The latter is not a persistent
cross-boot counter. `O_CREAT|O_EXCL` rejects collisions rather than
overwriting an existing name; a collision ends this attempt with
`write=fail`. Source: pinned XNU `iokit/Kernel/IOPMrootDomain.cpp`,
`initializeBootSessionUUID`, which generates the boot-session UUID.

After writing the six-key XML, the worker fsyncs and closes the temporary
file and attempts same-directory, same-mount `vn_rename`. It reads the
target regardless of the rename return, at most 8 KiB. `new` means byte
equality with the requested XML, `old` means equality with a readable
pre-operation snapshot, `different` means neither, and `unknown` means the
target could not be read. Only `new` produces `write=ok`; this can also
happen if the target already contained the requested bytes before a failed
rename. A matching readback does not prove activation or migration.

The polling and fixed panel remain default-off. The first row before a
snapshot is `ARK pending`, then
`ARK wait=<seconds> scan=<n> parsed=<n> state=<state> tgt=<prefix|none> plist=<yes|no|na> write=<pending|ok|fail|na>`.
The old no-unlink check-to-unlink race is absent; the custom rename
namei/compound-VFS contract and boot-UUID initialization ordering require
`deep_reviewer` review. Host builds do not prove APFS atomicity or device
execution; do not deploy before that review and independent verification.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-atomic-nounlink-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-atomic-nounlink-20261201-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-atomic-nounlink-20261201-b 1
cmp out/data-ark-atomic-nounlink-20261201-a/boot.img out/data-ark-atomic-nounlink-20261201-b/boot.img
```

The off and two on builds and `cmp` returned 0 (`self-checked`). Off boot
SHA-256 `e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both on boots SHA-256
`fbc9af564247c7e1d384cdf2851ce35a7982456fbedf422415789df40d453e30`.
No device VFS operation was performed.

## Historical read-only polling candidate

The user reports deep **FAIL** for the preceding write-enabled polling
candidate: `O_CREAT|O_EXCL` makes the new empty name visible before content
is written, so another service can read an incomplete plist. The preceding
`c158e8dc` write-enabled candidate is frozen and must not be deployed.
This candidate answers only whether a matching MCM container is observed
within the polling window; it does not create or modify files or directories.

The existing default-off startup hook, worker, 500 ms sleep and 120 s
monotonic deadline remain. `empty`, `no-match`, `metadata-bad` and
`scan-error` retry; `multi` stops; expiration reports `state=timeout`.
A unique metadata match is rechecked and then `Library/internal/data_ark.plist`
is looked up without following symlinks. `plist=yes` means a regular file was
observed, `no` means a path component was absent, and `na` means the lookup
or type could not be established. The log records size when available; the
plist contents are not read. A `unique` observation ends the worker.
An in-flight VFS operation can outlast the deadline.

The fixed row displays
`ARK wait=<seconds> scan=<n> parsed=<n> state=<state> tgt=<prefix|none> plist=<yes|no|na> write=disabled`.
Before initial publication or during a conflicting update it instead shows
`ARK pending write=disabled` or `ARK updating write=disabled`. A timeout
means no unique match was observed before the deadline; it does not prove
that no container existed between scans, nor identify who created it.
No state here proves activation or migration.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-readonly-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-readonly-20261201-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-readonly-20261201-b 1
cmp out/data-ark-poll-readonly-20261201-a/boot.img out/data-ark-poll-readonly-20261201-b/boot.img
```

All builds and `cmp` returned 0 (`self-checked`). Disabled boot SHA-256
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both enabled boots SHA-256
`2bedeae9fe3a69d612a41de651229a51a67edd05c7ec59f5a321c9f30c569791`.
Packed and logical seed pins remain unchanged. Source and undefined-import
gates reject the listed write APIs; they do not characterize filesystem
access-time or other implicit read effects. Host snapshot and metadata tests
are not target filesystem tests. This candidate still requires startup and
concurrency `deep_reviewer` review and independent `verifier` reruns.

## Historical write-enabled polling candidate — deep FAIL

The user reports one device observation of the preceding one-shot candidate:
`ARK scan=0 parsed=0 state=empty tgt=none plist=na write=na`. This indicates
that scan saw no UUID-shaped directories, not that a container could never
appear later. The user also reports that nuwa's retained Data already had
an MCM-created container, while this scratch Data is reloaded from seed;
those explanations were not independently checked here.

The same default-off `load_init_program` hook now starts one normal-priority
kernel thread and returns without waiting for its scan. The worker scans
immediately and sleeps 500 ms after each unsuccessful scan with
`assert_wait_deadline` and `thread_block`, until a 120-second monotonic
deadline. These are configurable source constants. The deadline is checked
before each scan and before an eligible write; a VFS call already in flight
is not forcibly cancelled and can run past the deadline.

`empty` and `no-match` continue; `metadata-bad` and `scan-error` are
reported and retried; `multi` stops without writing. A unique match is
rechecked, then the existing plist is left unchanged with `write=skip`.
Otherwise `O_CREAT|O_EXCL` ensures a competing creation is also skipped;
a newly created file is written, synced, closed and read back before
`write=ok`. Failure yields `write=fail` and ends the worker. Newly created
directories use 501:501/0755 and the new plist 501:501/0600; existing
directories are not changed. Timeout retains the last scan state and sets
`write=na`. A thread-start failure reports `scan-error` and `write=na`.
The pre-existing Data-mount failure panic remains before this hook.

Each scan publishes a consistent atomic snapshot for both existing fixed
rows. Before the first publication the row says `ARK pending`; a refresh
that cannot obtain a consistent snapshot in four tries says `ARK updating`
and retries on the next refresh. Otherwise it reads
`ARK wait=<seconds> scan=<n> parsed=<n> state=<state> tgt=<prefix|none> plist=<yes|no|na> write=<pending|ok|skip|fail|na>`.
After the worker exits its last snapshot remains fixed. Timing, scheduling,
MCM concurrency, live VFS operations and panel presentation have not been
observed on the device. A successful write does not establish migration or
activation; a later daemon-created plist may cause `skip`.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-20261201-final-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-20261201-final-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-poll-20261201-final-b 1
cmp out/data-ark-poll-20261201-final-a/boot.img out/data-ark-poll-20261201-final-b/boot.img
```

The disabled and both enabled host builds and `cmp` returned 0
(`self-checked`); the first two enabled attempts failed compilation because
the self-termination declaration was unavailable. Disabled boot SHA-256:
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
enabled boot SHA-256, both builds:
`c540e5b13b2eb9b4401a7e39d72b1058119d0165df12537df7dc04b45cc463b9`.
The seed remains pinned. The host snapshot test stresses concurrent updates;
metadata fixtures and build-time exclusive-create/no-truncate checks are also
host-only. This change requires startup and concurrency `deep_reviewer`
review and independent `verifier` reruns before any deployment.

## Historical direct write and fixed panel candidate

By user decision this candidate ports the direct-write behavior of the nuwa
`NuwaContainerArk` approach; it does not copy nuwa source or assets. It
creates no backup and does not retain old file contents. The replacement is
not atomic: failure after truncation can leave an empty or incomplete file.
The user accepts this risk. Finding 2 is also accepted: setting six state
fields simultaneously is an intervention, not evidence that activation or
migration succeeded. Absence of `Migration failed` is not a success criterion.

After a complete scan and recheck identify exactly one container,
`package/EnumaDataArk.c` creates missing `Library` and `internal` as
501:501/0755 without changing existing directory attributes. It creates a
missing plist exclusively as 501:501/0600; for an existing file it checks
the opened vnode against the held vnode and truncates only after the check.
This is equivalent to direct truncating write, but deliberately does not
pass `O_TRUNC` before the identity check. Existing file attributes are not
changed. It writes the six-key UTF-8 XML, fsyncs, closes and reads the target
back with an 8 KiB size ceiling. `write=ok` requires successful write, fsync,
close, and byte-for-byte readback; errors return without an added panic.
The pre-existing Data mount failure panic occurs before this hook and remains
unchanged. Runtime filesystem behavior and concurrent writers are unverified.

The boot page uses zero-based row 42 and the post-handoff live banner uses
zero-based fixed row 10, ahead of rotating detail rows. The live panel has 11
diagnostic rows and 23 total rows; each refresh samples the published one-shot
snapshot. Each buffer is 120 bytes and the visible width follows framebuffer
geometry. The row is absent when the default-off flag is disabled; before the
probe completes it reads `ARK pending`, then:

`ARK scan=<n> parsed=<n> state=<state> tgt=<prefix|none> plist=<yes|no|na> write=<ok|fail|na>`

`scan` counts UUID-shaped entries and `parsed` successfully parsed metadata;
states are defined below. `tgt` is at most eight UUID characters. `plist`
records the pre-write lookup, and `write=na` means no write was attempted.
Neither full UUIDs nor plist contents are displayed.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-direct-panel-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-direct-panel-20261201-a1 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-direct-panel-20261201-b 1
cmp out/data-ark-direct-panel-20261201-a1/boot.img out/data-ark-direct-panel-20261201-b/boot.img
```

All three builds and the comparison returned 0 (`self-checked`); the first
enabled attempt failed compilation due to an incorrectly scoped variable and
was rebuilt in a new output directory. The off boot SHA-256 is
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both on boots are
`d573b51239608fc1e8e03b33f94596db93881503675f3d44dc019b21049287ff`.
Packed and logical seed hashes match the original baseline. The build checks
zero/one hook calls and rejects a backup path in the source. Host panel and
metadata tests passed. No runtime filesystem or target rendering test was run;
this startup/concurrency change still requires `deep_reviewer` review and
independent `verifier` reruns before deployment.

## Historical read-only candidate after deep FAIL

The parent reports `deep_reviewer` **FAIL** on the earlier write candidate,
with two mandatory fixes; the actual two finding texts and reviewer identity
were not supplied to this implementer. Per the parent's instruction this
revision removed file creation, truncation, writes, ownership or mode changes,
and fsync instead of attempting another write path. The earlier write-capable
`out/data-ark-hook-v3-20261201-*` images are frozen and must not be deployed.

The unchanged hook remains in `load_init_program` after successful
`native_owner_data_prepare`, before initproc exec, guarded by
`XNU_ENUMA_DATA_ARK`; disabled and enabled linked kernels were checked for
zero and one direct calls respectively. The pre-existing Data mount failure
still panics before this hook; this observation does not change that path.

At commit `fffc4f62`, `package/EnumaDataArk.c` performed only vnode lookup, directory enumeration,
metadata reads and attribute queries. It checks the mount is APFS on the
expected Data device and refuses nonzero store mode; it performs no explicit
file-writing operation. Read-side filesystem effects such as access-time
updates have not been independently characterized. For each UUID-shaped
entry, `scan` counts attempted candidates and `parsed` counts successfully
parsed binary metadata files. After a full scan a single match is re-read
before it can be reported as unique. The first line is
`ENUDATAARK: scan=<n> parsed=<n> target=<prefix|none> state=<state> err=<errno>`:

* `empty`: enumeration completed with no UUID-shaped entries.
* `no-match`: enumeration completed with parsed candidates and no match.
* `multi`: at least two matches found; counting stops at the second match.
* `unique`: enumeration completed with one match whose metadata recheck matched.
* `metadata-bad`: a candidate metadata read or parse, or the unique-match
  recheck, failed; counts are partial and no unique target is claimed.
* `scan-error`: mount, directory, allocation, enumeration or limit check failed;
  counts are partial and `err` identifies the failure.

Only `unique` emits `ENUDATAARK: target exists plist=<yes|no|na>
size=<bytes|na> err=<errno>`. `no` means a component was absent; `na` means
existence or attributes could not be established. An existing regular file
can be `yes size=na` when size retrieval fails. It does not read plist content.
This pre-userspace snapshot cannot exclude a later-created container. None of
these observations, including an absence of `Migration failed`, proves
migration or activation succeeded.

The baseline is unchanged `out/seed-ls-a/boot.img` with packed seed
`3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5`
and logical seed
`396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67`.
Both enabled builds and the disabled build extracted matching seed hashes;
the other three non-kernel FAT members also matched the baseline.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-readonly-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-readonly-20261201-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-readonly-20261201-b 1
cmp out/data-ark-readonly-20261201-a/boot.img out/data-ark-readonly-20261201-b/boot.img
```

Host builds and `cmp` returned 0 (`self-checked`). Disabled boot SHA-256
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both enabled boots SHA-256
`db31e89cda02fbb23af2b22eda1c9d30e30b37eb3169d7fc69d070c7eaa16533`.
That historical enabled build checked source tokens and target-object imports against
write interfaces; this was not a runtime filesystem test. The changed probe
requires a new `deep_reviewer` review and independent `verifier` rerun; it has
not been deployed or tested on device.

## Earlier assessment and superseded write candidate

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

The later candidate implements the requested diagnostic, not proof that the
container exists at this point or that migration can be bypassed.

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
identifier keys. These host tests do not use an actual MCM fixture.

## Superseded write candidate based on the LaunchServices seed

The following records the previous candidate, which the parent reports as
deep **FAIL**. It is historical only and is not the read-only candidate above.

`patches/xnu/enuma-data-ark.patch:3-12` adds one
`XNU_ENUMA_DATA_ARK`-guarded call in `load_init_program`, immediately after
`native_owner_data_prepare` returns and only if it succeeds. In the generated
candidate source the call is at `bsd/kern/kern_exec.c:8339-8344`. The guard
is undefined/off by default; the dedicated build supplies 0 or 1. The existing
Data mount failure still panics and the hook does not run or log in that
case: changing this pre-existing failure behavior is outside the brief.

`package/EnumaDataArk.c` requires store mode 0, checks `/private/var` is
read-write APFS on the device returned by the Data mount, then walks
`containers/Data/System`. It scans UUID-shaped entries with bounded dirents
and metadata reads, refuses malformed/inaccessible entries, and writes only
after exactly one metadata match and a second metadata read. It does not call
MCM. Missing paths, no matches, multiple matches, and other errors log
`ENUDATAARK: matched=none|<prefix> write=0|1 result=<errno>` and return;
`write=1` means attempted, not successful. It does not print a full UUID.
The code creates new `Library`/`internal` directories at 501:501/0755 and
creates or rewrites `data_ark.plist` at 501:501/0600, checking attributes.
An existing file is opened without following links and truncated only after
the held vnode and mount match the opened vnode.

The source scan is one-shot before userspace. If MCM creates the UUID later,
this candidate logs no match and does not retry. The matcher only accepts
supported binary plists of at most 4096 bytes; malformed metadata or more
than 1024 UUID entries fails closed. No VFS scan/write behavior has been
exercised in a running kernel.

The baseline is `out/seed-ls-a/boot.img` SHA-256
`330d4cfc3cc5d143e85be5e328f383500d585cc8fb86c01dde6289192a0b8b58`;
the user's statement that this is the device's current image was not checked
on device. It already contains the two `FrontBoard` and `MobileInstallation`
directories. No additional seed content was added: the user reports the MCM
container parents already exist but are empty, precreated named SystemGroup
directories are not a substitute for random MCM UUIDs, and launchd,
LaunchServices and FrontBoard database contents cannot be invented.

Both output variants retain the same packed seed: 2,302,096 B,
`3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5`;
official `packed_ramdisk.inspect()` reports 2,146,996,224 logical B,
`396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67`.
The four non-kernel FAT member hashes match the baseline.

```sh
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-hook-v3-20261201-off 0
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-hook-v3-20261201-a 1
python3.11 -B candidates/data-ark-20261201/build.py out/data-ark-hook-v3-20261201-b 1
cmp out/data-ark-hook-v3-20261201-a/boot.img out/data-ark-hook-v3-20261201-b/boot.img
```

The host builds returned 0 and the final `cmp` returned 0. Off boot SHA-256
`e36ac3d797617d8cdd6ff34ea89414d120740ff4b01332b18798aa4dbe286ac1`;
both on boots SHA-256
`b7d8238e24dcca987752e3d0f0522e0bfd87adaa97c9a763b3cea3f5909a6114`.
The build checks the final linked `load_init_program` has respectively zero
and one direct calls and checks both native and prelink for undefined symbols.
The off image is not byte-identical to the baseline because the kernel was
rebuilt; complete disabled-path machine-code equivalence was not established.
An earlier build used a fuzzy patch application at the wrong function; those
outputs are frozen and must not be deployed. The corrected recipe uses
`--fuzz=0` and checks the unique source anchor.

Overwriting is non-atomic: truncation, short writes or later errors can leave
an empty or incomplete plist, and newly created directories may remain.
The vnode check does not exclude concurrent writers or later renames.
Incorrect metadata identity could corrupt another container or destroy its
previous file. `Activated` and migration-completion fields are assertions, not
proof of activation or migration; 21H461 version-equality behavior is unproven.
Scratch Data is volatile and does not establish persistence. DataArk failures
return to startup, but VFS/runtime behavior is unverified.

The candidate has not received required `deep_reviewer` review or independent
`verifier` reruns and must not be deployed on these self-checks.
