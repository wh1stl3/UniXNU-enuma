# XNU ramoops capture: offline investigation

Status: host-only core and source investigation; no integrated writer, kernel
build, device access or runtime validation. This is not a deployable channel.

`package/EnumaRamoopsCore.h` provides a checked window-overlap predicate and
a single-writer DBGC append algorithm with a one-time wrap marker. Its caller
must supply serialization, mapping attributes and publication barriers; it is
not connected to XNU. `package/EnumaRamoopsCoreTests.c` exercises the core on
host memory. The compile-time switch, sampling, panic hook and builds remain
unimplemented.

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
