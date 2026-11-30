# XNU ramoops capture: offline investigation

Status: candidate writer; build and runtime status must be taken from the
candidate's result. No device access or runtime validation.

`package/EnumaRamoopsCore.h` provides a checked window-overlap predicate and
a single-writer DBGC append algorithm with a one-time wrap marker. Its caller
must supply serialization, mapping attributes and publication barriers; it is
is compiled into an isolated r65 candidate by `scripts/build-enuma-ramoops.py`.
`package/EnumaRamoopsCoreTests.c` exercises the core on host memory.
The writer takes bounded snapshots under `bsd_log_lock(false)` and polls at
100 ms. A backwards cursor marks a wrap, not proof of lost data; one or more
full wraps between polls remain undetectable. Buffer replacement resets the
cursor. The first sample begins at the then-current cursor.

`XNU_ENUMA_BOOTRAMOOPS=1` enables the candidate; the builder's `--enabled 0`
disables it. `bsdinit_task` starts the worker after BSD initialization.
It compares boot args `physBase/memSize` against the whole 4 MiB region before
mapping or reading it, and emits the check and thread status to the console.
The stock patched panic screen parks before invoking any kernel hook
(`UniXNU/scripts/xnu-panic-screen.c:279-282`). No panic hook is installed:
a nonblocking, no-lock panic writer cannot safely share the existing
single-writer header with a worker on another CPU. Final panic text can be lost.

## Isolated host build, 2026-12-01

`scripts/build-enuma-ramoops.py` replays the r65 recorded link with its r64
`bsd_init.c` and replaces only that object and the payload kernel. The
insertion is at `bsdinit_task`, after BSD initialization and before
`load_init_program`; it includes `package/EnumaRamoops.inc` and compiles the
call only with `XNU_ENUMA_BOOTRAMOOPS=1`. The check uses
`PE_state.bootArgs->physBase/memSize` before `ml_io_map`. It does not establish
that the firmware reservation, boot args or memory attributes remain valid
at runtime. The worker is the only ring writer in XNU; it neither invokes
the firmware after handoff nor participates in panic.

The replay strips linker debug records with `-Wl,-S`: the first two builds
had identical `bsd_init.o` but differed in LINKEDIT path and timestamp
records. The enabled final pass1 and pass2 `boot.img` files compare equal
with `cmp` and both have SHA-256
`09124288038ca638564720cebd427db6213095d6192d6f321ace32567909d06f`;
the disabled image is
`8eba9f262e252ff5f1fd2f53b9c20b8c0a4ce9da2be768bd077073b98d720df7`.
Each image is 169951232 bytes. The enabled kernel contains the worker and
eight `ENURAMOOPS:` strings; the disabled kernel contains neither. Final
disassembly shows `bsdinit_task` calling `ml_io_map` and `kernel_thread_start`.
Both final `boot.img` embedded payloads match their generated payloads.
These checks are self-checked only. The r65 baseline is a historical
diagnostic, not the latest device candidate; no ABI requalification, final
review or device validation is claimed. Do not deploy either image.

From the device repository in WSL root, choosing fresh output directories:

```sh
/home/wh1stl3/.local/bin/python3.11 -B scripts/build-enuma-ramoops.py \
  --enabled 0 --output out/ramoops-check-disabled
/home/wh1stl3/.local/bin/python3.11 -B scripts/build-enuma-ramoops.py \
  --enabled 1 --output out/ramoops-check-pass1
/home/wh1stl3/.local/bin/python3.11 -B scripts/build-enuma-ramoops.py \
  --enabled 1 --output out/ramoops-check-pass2
cmp out/ramoops-check-pass1/boot.img out/ramoops-check-pass2/boot.img
```

## Existing ring and reference

`uefi-enuma/Platforms/Xiaomi/enumaPkg/Library/MemoryMapLib/MemoryMapLib.c`
reserves `0xb0000000..0xb0400000` in the firmware map. Its
`RamoopsLogLib.c:11-21,35-39,98-133` uses the first 2 MiB for console and
the second 2 MiB for pmsg, without ECC. The console persistent-ram header is
three 32-bit words: signature `0x43474244` (bytes `DBGC`), next write offset,
and used length. The remaining `0x1ffff4` bytes form a circular buffer. The
firmware appends data before updating the header; the oldest bytes are lost
when the ring fills. Thus appending using the same format preserves the earlier
firmware log only until normal ring wrap. Resetting a valid header or treating
the console as an XNU panic-log buffer would destroy the existing contents.

Reference: `xVanTuring/UniXNU-pipa@cdb3d62771e31d48d832853ee0c90964346d78da`,
`package/BootRamoops.c`, BSD-2-Clause-Patent. Its `messages()` samples
`msgbufp`, `msg_size`, `msg_bufx` and `msg_bufc`, copies the delta in one or
two segments, and polls every 100 ms. A full wrap between samples cannot be
distinguished from no new data. The first sample starts at `(x + 1) % size`,
so it is not proof that every old message is captured.

The reference uses `ml_io_map` on the console, masks local interrupts and
takes an atomic spin lock for output, then issues `dsb sy`. Its panic screen
calls `boot_progress_panic_hook` after rendering the panic; the hook waits
boundedly and forcibly clears the lock, drains msgbuf and appends captured
panic text. That forced unlock is not a safe multi-CPU ownership protocol.
The source comments assume one running CPU, whereas its current board
configuration lists eight CPUs; neither fact establishes the enuma panic
quiescence contract. The reference also changes watchdog, reset, SPMI and CPU
frequency state; none of those operations is part of this investigation.

The reference hardcodes the same address in the writer. No ramoops DT/ADT
node was found in its checked-in board DTS or `board.toml`; its reader uses
the stock Linux kernel's `ramoops_memreserve=4M` arrangement. This search does
not establish the effective firmware memory map or runtime ADT on pipa.

## Reservation and mapping

The enuma firmware reservation is a UEFI-side fact, not by itself proof of
the XNU allocator or mapping contract after ExitBootServices. The board DTS
`dts/enuma.dts:17-35` describes a single DRAM span including this address
and explicitly leaves reserved-memory incomplete. The pinned generator
`UniXNU/scripts/unixnu/devicetree.py:290-340,364-389` constructs the ADT
without exporting FDT `/reserved-memory`; simply adding a Linux-style node
does not reserve it in XNU.

The pinned DarwinBoot source `DarwinBoot.c:495-529,722-749` allocates the
kernel window from UEFI conventional memory and passes its base and size in
boot arguments. The firmware RAMOOPS entry is reserved, which supports
non-overlap at UEFI allocation time; the final effective memory map,
XNU allocator boundaries, any physical-map aliases, and persistence of the
reservation across the actual handoff still need evidence for the candidate.
`owned_memory_size` is a requested contiguous window, not a standalone
reservation of this external ring.

`CONFIG_XNU_DT_PANIC_REGION` changes the embedded panic log lookup and maps
an Apple-format panic buffer (`patches/xnu/native-dt-panic-region.patch`).
It is not a pstore console writer or an established allocator reservation;
pointing it at the firmware ring would conflict with the DBGC format.
An extra `/chosen` address property could describe a range to a new writer
but is not itself an allocator exclusion. No board-only property has been
shown to establish all required reservation and cache-attribute guarantees.

## Candidate design and review gates

Only after confirming the full reservation and mapping contract, a
default-off `XNU_ENUMA_BOOTRAMOOPS` writer could append to the existing valid
console ring and leave the pmsg half untouched. It must have a defined
policy for an invalid header rather than silently erasing the firmware
record; it must also serialize header/data publication against all writer
and panic contexts. A periodic msgbuf consumer and a panic final drain need
an actual enuma integration point and verified XNU msgbuf ABI. The pipa
screen hook is not present in the enuma sources found by this investigation.

Deep review is required for (1) UEFI-to-XNU reservation and ownership,
including actual handoff range, (2) mapping type and cacheable aliases,
device visibility and barriers, (3) concurrent msgbuf access and wrap loss,
(4) panic reentry, stopped CPUs and lock ownership, (5) 100 ms polling and
startup timing, (6) normal console ring wrap and pmsg boundary, and
(7) warm-reset retention versus cold power loss. A barrier alone is not
evidence that dirty cache lines reach DRAM. Do not infer DMA ownership or
introduce MMIO/reset/watchdog writes from the pipa implementation.

## Readback

After a separately authorized warm return into an already available
recovery, identify the unique enuma device per the project access rules.
If that recovery kernel actually has ramoops configured at this address and
pstore already mounted, an output-only read is:

```sh
adb -s <enuma-serial> shell ls -l /sys/fs/pstore
adb -s <enuma-serial> exec-out cat /sys/fs/pstore/console-ramoops-0 > console-ramoops-0.txt
```

Recovery pstore configuration, mounting, permissions and retained contents
are not established by the Android readback. An empty directory does not
prove the writer failed. If pstore is not mounted or its ramoops backend is
absent, this DRAM is not readable through `dd` on a block partition. A raw
read would require a recovery kernel or module that exposes this physical
range for reading, or `/dev/mem` that exists and permits reads of the range;
neither is established here. `/proc/kcore` uses kernel virtual mappings and
cannot be assumed to provide a direct physical offset. If no suitable
interface exists, the log cannot currently be read back. Recovery startup
and its own firmware/kernel may alter the buffer. Existing Android
firmware-only readback is documented in `docs/firmware-log-capture.md`.
