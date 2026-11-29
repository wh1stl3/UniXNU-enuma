# r64 ShengUfs source rebuild — 2026-11-29

Status: **self-checked, host only**. This rebuild restores the existing r64
archive; it does not approve a new storage provider, change `storeBound`,
enable a store mode, or establish persistence or device behavior.

## Source and build inputs

The old `scripts/replace-sheng-ufs-r64.sh` copied the r64 archive over the feed
archive. The original compilation is instead recorded in
`out/ufs-sm8250-ustack-20261124-r64/commands.json` at
`compile-NativeUfs.o` (lines 3547–3989) and `archive-libShengUfs.a`
(lines 3991–3999), **not** in the later bb-trace command record. The former
file's SHA-256 is `701376e90e392f149e622d9055649a78bd35c336cfff80353c34e263e5476ac9`.
Its `-I` and `-iquote` both select
`out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/merged-source/`;
that directory still contains `RootWarmInput.h`. The missing file in the
historical r69 attempt was missing **from the feed/source include path used
there**, not from this retained r11 directory.

`candidates/shengufs-r64-source-20261129/Source/` holds byte-for-byte copies:

| Snapshot | Original input | SHA-256 / provenance |
| --- | --- | --- |
| `native/NativeUfs.cpp` | r64 `source/NativeUfs.cpp` | `7ec57752896a57621ba02a14449a8b81fd15a79a8e0b5a92576c8b2548dfab6b` |
| `headers/*.h` | r11 `merged-source/*.h` | All 34 copied; each hash is in `input-pins.json`. `RootWarmInput.h` is `873d7365237d75896ad8e25fc53ddb662c17c64dade05603411a10632557eb51`. |
| `device/EnumaStoreGeometry.inc` | `package/EnumaStoreGeometry.inc` | `769981c7b24c9d298adcb9e0022dc013158e4ec785b906eee0d06d44220f6a09`; last repository change `d25362df5e4dabee4c2facfdce58e24adc2c3487`. |
| `ram/PersistOverlay.h` | `out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged/` | `d3de39a34bfeae5b2235a7bdde8653b658b395cd869300190c690e8b4f13616b`. |
| `headers/tests/{RootLayout.cpp,RootPublication.cpp,RootWindowRead.host.cpp}` | r11 `merged-source/tests/` | Exact copied host fixtures and individual SHA-256 pins in `input-pins.json`; no fixture code changed. |

The r11 source is a locally modified snapshot, not a proved upstream commit.
Its `startroot-wip.patch` SHA-256 is
`eca641792002bb0d592d17590e93f90cbdb0ceb7719964d2a41ea9092b91770e`;
the earlier `sm8250-policy.patch` cited in its result record is absent at that
recorded path. No patch replay or invented upstream identity is claimed.
`docs/shengufs-clean-baseline-20261125.md` records why the historical
`38c19c2b` label is not an established commit. The r64 manifest's
`source_pin=d8b80295118ef25ac3a784134bcf95cd8e88109f` was not resolvable in
the local base or device repository and is not presented as a ShengUfs pin.
The `UfsObservedSmmu.h` source itself attributes its algorithm to
`FFT-infra/NativeUfs-alioth@355d174c6dcf42abea0bf5bf093fe4af0bbd2cbe`.
The manifest records the precise local copy path, repository, revision status,
license and hash for **each** copied file. `PersistOverlay.h` and its license
are byte-identical to `UniXNU/RamBlock@4be2d7eb05ef5a98126c91e0302c149140c0e3e1`.
Nine header/notice files also match
`UniXNU/ShengUfs@99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0`; this is a byte
comparison, not proof that commit was the historical r11 parent. Other local
snapshot revisions remain unknown. The stored r64 compile arguments and
`llvm-ar rcsD` reuse the construction in
`wh1stl3/UniXNU-enuma@a05d60c6908834fae9f7eb8f2c46b6ecd169a0ad:scripts/build-enuma-r64-ustack.py`;
that script's source transform comes from
`@d25362df5e4dabee4c2facfdce58e24adc2c3487:scripts/build-enuma-r40-storegeom.py`.
Those scripts also build or package unrelated artifacts, so the narrow
archive-only wrapper replays the captured command rather than executing their
whole workflows.

Source SPDX headers state BSD-2-Clause-Patent except
`UfsVisibleRouteFields.h`, which states MIT and preserves its copyright and
permission notice. Its documented algorithm source is
`UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241:ArmSmmu4KStreams.c`.
The r11 `LICENSE` and
`ObservedSmmu-LICENSE` supplied with the snapshot are BSD-2-Clause, and both
are preserved unchanged. The RamBlock snapshot supplies its own
BSD-2-Clause-Patent `LICENSE`, also retained. The discrepancy is recorded,
not resolved by assigning a different license to the original snapshot.

`compile-command.json` is the original argv/cwd, SHA-256
`82fa96782b3da82197ebe04884d6e61b65ab0a45e888f9c10a7a48ae012f1624`.
`input-pins.json` pins all 43 snapshot files, the compiler, archiver and all
450 actual dependency paths/hashes from `clang -MD`: 31 snapshot dependencies
and 419 external dependencies. The external inputs include the prepared XNU
headers, generated headers/sanitizer list, storage ABI headers,
`verified_root.h`, and `VerifiedBlockPolicy.h`; no Apple header or binary is
copied into Git. **This is source-self-contained for the original UFS
configuration, not a portable clean-machine XNU SDK.** The 419 external files
and original recorded cwd must still be available at their pinned absolute
paths, or the recipe stops before replacing the destination.

Compiler: `/opt/unixnu-linux/llvm/bin/clang-24`, version `24.0.0git`
(`llvm-project` `58c46bae21181fb4240cf964461bea738d96d50e`), current binary
SHA-256 `ef33ad671b357e1542747fd6776e32c36b01c8ad08aa29fe9f95ff7804cca8f0`.
Archiver: `/usr/bin/llvm-ar`, Ubuntu LLVM 14, SHA-256
`08a0bd821e1bd875fa567f4867220426a05abb3e0833d445de86eecef2238304`.
Those are the tools measured for this rebuild; the old record did not pin
their executable hashes. Base UniXNU HEAD was
`693f5d9cae8a408dd18b39f3f9fdc4228c934241`; observed upstream main was
`47657585ad2b357de7d544e7bd94057d0cef6c13`.

## Rebuild and comparison

Running the original argv with only output/depfile changed first failed at
`EXPORT_HDRS/osfmk/vm/vm_kern.h:629`: clang's missing designated
`kmg_type_hash` initializer warning was promoted by `-Werror`. The reason the
historical invocation succeeded is not established. The rebuild adds only
`-Wno-error=missing-designated-field-initializers`, `-MD/-MF`, and four
`-ffile-prefix-map` options to preserve the original source and header paths.
It also removes compiler environment overrides. The compiler, original
remaining argv, optimization, defines, include order and target are otherwise
retained.

| Artifact | Size | SHA-256 | Comparison |
| --- | ---: | --- | --- |
| `NativeUfs.o` | 523,392 | `c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32` | Byte-identical to r64 object. |
| `libShengUfs.a` | 526,528 | `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89` | Byte-identical to r64 archive, using member name `NativeUfs.o` and `llvm-ar rcsD`. |

Byte identity proves equality of archive members, symbols and instruction
bytes for this rebuild; it is not a runtime or ownership validation. Naming
the archive member `NativeUfs-diagnostic.o` instead produced a different
archive even though the object bytes were identical; the final recipe uses
the original member name. `llvm-nm -g --defined-only` found the same 82 global
definitions, and `llvm-objdump -d` of `_native_ufs_store_open` and
`_native_ufs_block_authenticates` matched. The snapshot-local `.gitattributes`
disables Git line-ending conversion for the pinned source and JSON inputs and
preserves the original `RootCommands.h` EOF blank line without a whitespace
check error.

The copied `RootLayout`, `RootPublication` and `RootWindowRead.host` fixtures
were compiled with their recorded r11 `clang++`/ASan/UBSan parameters and run
against the copied headers. All three exited 0; they exercise host fixtures,
not device UFS behavior.

The replacement recipe now compiles the tracked source snapshot, checks every
pin, checks that the actual dependency closure has not changed, requires both
object and archive hashes above, and only then atomically replaces the
existing destination archive. It does not read or copy the old archive. The
hash gate intentionally rejects source changes: a future provider modification
requires its own pin, validation and the applicable DMA/concurrency review.
The historical recipe's ABI compatibility with a separately changed kernel
tree is not established merely by this reproduction.

## Rerun

On the same prepared WSL host, from the device repository:

```sh
DEVICE=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3 -m unittest discover -s "$DEVICE/scripts/tests" -p test_rebuild_sheng_ufs_r64.py -v
T=$(mktemp -d "$DEVICE/out/r64-verifier-XXXXXXXX")
mkdir -p "$T/build/sheng-ufs"
FIX="$DEVICE/candidates/shengufs-r64-source-20261129/Source/headers/tests"
HOST="$DEVICE/out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/host-tests"
FLAGS="-std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie"
clang++ $FLAGS -I "$HOST" "$FIX/RootLayout.cpp" -lcrypto -lz -o "$T/RootLayout"
clang++ $FLAGS -I "$HOST" "$FIX/RootPublication.cpp" -o "$T/RootPublication"
clang++ $FLAGS -I "$HOST" "$FIX/RootWindowRead.host.cpp" -o "$T/RootWindowRead"
"$T/RootLayout" && "$T/RootPublication" && "$T/RootWindowRead"
printf 'feed-placeholder' >"$T/build/sheng-ufs/libShengUfs.a"
(cd "$T" && UNIXNU_DEVICE="$DEVICE" sh "$DEVICE/scripts/replace-sheng-ufs-r64.sh")
sha256sum "$T/build/sheng-ufs/libShengUfs.a"
cmp "$T/build/sheng-ufs/libShengUfs.a" "$DEVICE/out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a"
git -C "$DEVICE" diff --check
/home/wh1stl3/.local/bin/python3.11 /mnt/d/Code/PortingiOS/UniXNU/scripts/porting-record.py check \
  --device "$DEVICE" --base origin/feat/step10-ramblock-probe
```

The original archive is used only by the optional final `cmp`, not by the
recipe. The implementer ran the host unit tests and the recipe in a fresh
test build directory; independent `verifier` rerun is pending. No full kernel
link, package build, device command, flash, or restart was performed.
