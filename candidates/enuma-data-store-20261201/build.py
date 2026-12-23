#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the default-off enuma Data store overlay on the live bootprogress candidate."""
import argparse
from pathlib import Path
import tomllib
from types import SimpleNamespace

OLD = "        true, true, false,\n"
OLD_COMMENT = """      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement
      // of the write-addressing geometry exists in this chain, so mode-2 store open stays
      // fail-closed ("store geometry not owner-bound") until a real binding is added.
"""
NEW_COMMENT = """      // RootLayout validates the primary GPT before this point; this is not owner placement authentication.
      // A candidate build may opt into the existing store window after signed root verification.
      // The default build retains its fail-closed storeBound value.
"""
NEW = """#if XNU_ENUMA_DATA_STORE
#line 2971
        true, true, true,
#else
#line 2971
        true, true, false,
#endif
#line 2972
"""


def stage(text):
    text = stage_windows(text)
    field = "  bool storeBound;     // the write-addressing geometry is bound to an owner-authenticated statement\n"
    if text.count(OLD) != 1 or text.count(OLD_COMMENT) != 1 or text.count(field) != 1:
        raise ValueError("r64 storeBound initializer seam differs")
    return (text.replace(field, "  bool storeBound;     // the write-addressing geometry is admitted for store writes\n", 1)
            .replace(OLD_COMMENT, NEW_COMMENT, 1).replace(OLD, NEW, 1))


def need(condition, message):
    if not condition:
        raise ValueError(message)


def replace_once(text, old, new):
    need(text.count(old) == 1, f"r64 seam differs: {old.splitlines()[0]}")
    return text.replace(old, new, 1)


class GatedEdits:
    def __init__(self, text):
        self.text = text
        self.edits = []

    def add(self, old, new):
        need(self.text.count(old) == 1, f"r64 seam differs: {old.splitlines()[0]}")
        start = self.text.index(old)
        self.edits.append((start, start + len(old), new))

    def body(self, name, transform):
        signature = self.text.index(name)
        start = self.text.rindex("\n", 0, signature) + 1
        end = self.text.index("\n}\n", signature) + 3
        old = self.text[start:end]
        self.add(old, transform(old))

    def render(self):
        tail = len(self.text)
        result = self.text
        for start, end, new in sorted(self.edits, reverse=True):
            need(end <= tail and self.text[start - 1] == "\n" and self.text[end - 1] == "\n",
                 "overlapping or partial-line candidate edits")
            line = self.text.count("\n", 0, start) + 1
            resume = self.text.count("\n", 0, end) + 1
            old = self.text[start:end]
            result = (result[:start] + f"#if XNU_ENUMA_DATA_STORE\n#line {line}\n" + new +
                      f"#else\n#line {line}\n" + old + f"#endif\n#line {resume}\n" + result[end:])
            tail = start
        return result


def stage_commands(text):
    edits = GatedEdits(text)
    edits.add(
        """// Run a SCSI command. direction 0: no data, 1: host -> device from the DMA data area (already filled by the caller), 2: device
// -> host into the DMA data area. Callers other than hostWrite4k never pass direction 1.
""",
        """// The write source is copied only after the controller preflight succeeds.
// After publication the caller owns the transport lock through completion and poison handling.
""")
    edits.body("static IOReturn hostScsiDir (", lambda s: replace_once(
        replace_once(replace_once(s, "hostScsiDir (", "hostScsiDirLocked ("),
                     "uint32_t *scsiStatus)", "uint32_t *scsiStatus, const void *src = nullptr)"),
        "  if (!hostClearUcd ()) return kIOReturnNotReady;\n",
        "  if (!hostClearUcd ()) return kIOReturnNotReady;\n"
        "  if (direction == 1) memcpy (gHost.virt + kDataOffset, src, dataBytes);\n"))
    edits.add("  return hostScsiDir (lun, cdb, cdbLength, dataBytes ? 2U : 0U, dataBytes, timeoutUs, scsiStatus);\n",
              "  return hostScsiDirLocked (lun, cdb, cdbLength, dataBytes ? 2U : 0U, dataBytes, timeoutUs, scsiStatus);\n")

    def locked(s, name):
        s = replace_once(s, name + " (", name + "Locked (")
        s = replace_once(s, "  IOLockLock (gHost.lock);\n", "")
        return replace_once(s, "  IOLockUnlock (gHost.lock);\n", "")

    edits.body("static IOReturn hostRead4k (", lambda s: replace_once(
        locked(s, "hostRead4k"), "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||") + """
static IOReturn hostRead4k (uint8_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  IOLockLock (gHost.lock);
  const IOReturn status = hostRead4kLocked (lun, lba, blocks, dst);
  IOLockUnlock (gHost.lock);
  return status;
}
""")
    for name, args in (("hostStoreOpen", "uint64_t first, uint64_t blocks"),
                       ("hostLogOpen", "uint64_t first, uint64_t blocks"),
                       ("hostInWindow", "uint64_t lba, uint32_t blocks")):
        edits.add(f"static bool {name} ({args})\n", f"static bool {name}Locked ({args})\n")

    def write_locked(s):
        s = locked(s, "hostWrite4k")
        s = replace_once(s, "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||")
        s = replace_once(s, "hostInWindow (", "hostInWindowLocked (")
        s = replace_once(s, "  memcpy (gHost.virt + kDataOffset, src, blocks * 4096U);\n", "")
        return replace_once(s, "hostScsiDir (0, cdb, 10, 1, blocks * 4096U, 2000000, &scsi)",
                            "hostScsiDirLocked (0, cdb, 10, 1, blocks * 4096U, 2000000, &scsi, src)")

    edits.body("static IOReturn hostWrite4k (", write_locked)
    edits.body("static IOReturn hostSyncCache (", lambda s: replace_once(replace_once(
        locked(s, "hostSyncCache"), "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||"),
        "hostScsiDir (", "hostScsiDirLocked ("))
    return edits.render()


def stage_windows(text):
    edits = GatedEdits(text)
    old = text[text.index("// Monotonic revocation generation."):text.index("// The diagnostic log (sheng-log=1)")]
    edits.add(old, """// The transport lock has kernel lifetime; its publication is one-shot.
static IOLock *gStoreHostLock;
static uint64_t gStoreEpoch;

class StoreTransportGuard {
  IOLock *const lock;
public:
  explicit StoreTransportGuard (IOLock *held) : lock (held) { if (lock) IOLockLock (lock); }
  ~StoreTransportGuard () { if (lock) IOLockUnlock (lock); }
  StoreTransportGuard (const StoreTransportGuard &) = delete;
  explicit operator bool () const { return lock != nullptr; }
};

static IOLock *publishedStoreLock ()
{
  return __atomic_load_n (&gStoreHostLock, __ATOMIC_ACQUIRE);
}

static void publishStoreGeometry (const StoreGeometry &geometry)
{
  StoreTransportGuard guard (gHost.lock);
  gStoreGeometry = geometry;
  __atomic_store_n (&gStoreHostLock, gHost.lock, __ATOMIC_RELEASE);
}

static void revokeStoreGeometry ()
{
  StoreTransportGuard guard (publishedStoreLock ());
  if (!guard || !gStoreGeometry.valid) return;
  ++gStoreEpoch;
  gStoreOpen = false; gStoreBlocks = 0; gStoreFirst = 0;
  gLogOpen = false; gLogBlocks = 0; gLogFirst = 0;
  gStoreRegionFirst = 0; gStoreRegionBlocks = 0;
  gLogRegionFirst = 0; gLogRegionBlocks = 0;
  gStoreGeometry = {};
}
""")
    edits.body("static unsigned storeMode (", lambda _: """static unsigned storeMode (void)
{
  uint32_t value = 0;
  if (!PE_parse_boot_argn ("sheng-data-persist", &value, sizeof (value)) || value > 2) return 0;
  return value;
}
""")
    guard = """  StoreTransportGuard guard (publishedStoreLock ());
"""
    open_guard = guard + """  if (!guard) {
    if (why) *why = "no root layout";
    return 0;
  }
"""

    def open_locked(s):
        s = replace_once(s, "  const uint64_t epoch = __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE);\n", open_guard)
        s = replace_once(s, "hostStoreOpen (", "hostStoreOpenLocked (")
        start = s.index("        // Revalidate")
        end = s.index("\n      }", start)
        return s[:start] + "        if (firstLba) *firstLba = first;\n        ok = 1;" + s[end:]

    edits.body("int native_ufs_store_open (", open_locked)
    transfer = """enum class StoreWindow { Data, Log, Export };

static bool storeWriteAllowedLocked ()
{
  return gStoreGeometry.storeBound && gStoreOpen;
}

static bool windowTransfer (StoreWindow window, uint64_t rel, uint32_t blocks, void *dst, const void *src, bool fua = true)
{
  if ((!dst && !src) || !blocks) return false;
  IOLock *lock = publishedStoreLock ();
  if (!lock) return false;
  uint64_t epoch = 0;
  bool firstChunk = true;
  while (blocks) {
    const uint32_t chunk = blocks > kDataMax / 4096 ? kDataMax / 4096 : blocks;
    {
      StoreTransportGuard guard (lock);
      if (firstChunk) epoch = gStoreEpoch;
      if (epoch != gStoreEpoch || !gStoreGeometry.valid || !gStoreGeometry.ownerVerified ||
          !gHost.ready || gHost.poisoned) return false;
      const bool data = window == StoreWindow::Data;
      if (data ? (src && !storeWriteAllowedLocked ()) : !gLogOpen) return false;
      const uint64_t length = data ? gStoreRegionBlocks :
                               window == StoreWindow::Export ? kExportBlocks : gLogRegionBlocks;
      if (rel >= length || blocks > length - rel) return false;
      const uint64_t base = data ? gStoreRegionFirst :
                             window == StoreWindow::Export ? gLogRegionFirst - kExportBlocks : gLogRegionFirst;
      const uint64_t lba = base + rel;
      const IOReturn status = src ? hostWrite4kLocked (0, lba, chunk, src, data && fua) :
                                    hostRead4kLocked (0, lba, chunk, dst);
      if (status != kIOReturnSuccess) return false;
    }
    if (src) src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    else dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    firstChunk = false;
    rel += chunk;
    blocks -= chunk;
  }
  return true;
}

"""
    def endpoint(s, body):
        return s[:s.index("\n{\n")] + "\n{\n" + body + "}\n"

    edits.body("int native_ufs_store_read (", lambda s: transfer + endpoint(
        s, "  return windowTransfer (StoreWindow::Data, rel, blocks, dst, nullptr);\n"))
    edits.body("int native_ufs_store_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src, true);\n") +
        'extern "C" int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src)\n{\n'
        "  return windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src, false);\n}\n")
    edits.body("int native_ufs_store_sync (", lambda s: endpoint(
        s, guard + "  return guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&\n"
        "         storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;\n"))
    edits.body("int native_ufs_log_open (", lambda s: replace_once(
        replace_once(s, '  const char *reason = "";\n', open_guard + '  const char *reason = "";\n'),
        "hostLogOpen (", "hostLogOpenLocked ("))
    edits.body("int native_ufs_log_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Log, rel, blocks, nullptr, src);\n"))
    edits.add('extern "C" uint64_t native_ufs_export_blocks (void) { return gLogRegionBlocks ? kExportBlocks : 0; }\n',
              'extern "C" uint64_t native_ufs_export_blocks (void)\n{\n' + guard +
              "  return guard && gLogOpen ? kExportBlocks : 0;\n}\n")
    edits.body("int native_ufs_export_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Export, rel, blocks, nullptr, src);\n"))
    edits.body("int native_ufs_log_sync (", lambda s: endpoint(
        s, guard + "  return guard && gLogOpen && hostSyncCacheLocked () == kIOReturnSuccess;\n"))
    edits.body("unsigned native_ufs_store_gpt_check (", lambda s:
        replace_once(s, "{\n", "{\n" + guard + "  if (!guard) return 1;\n")
        .replace("hostRead4k (", "hostRead4kLocked ("))
    edits.add("  revokeStoreGeometry ();\n  gPendingStoreGeometry = {};\n",
              "  // Before bring-up there is no transport lock and the store is statically unpublished.\n"
              "  gPendingStoreGeometry = {};\n")
    return edits.render()


def stage_args(data, enabled, reset=False):
    need(not reset or enabled, "--reset requires --enable")
    old = tomllib.loads(data.decode())
    entry, = (item for item in old["entry"] if item["id"] == "xnu")
    args = entry["args"]
    need(not any(token.split("=", 1)[0] in {"sheng-data-persist", "sheng-data-reset"}
                 for token in args.split()), "baseline already specifies store mode or reset")
    if not enabled:
        return data
    needle = b'args = "' + args.encode() + b'"\n'
    need(data.count(needle) == 1, "baseline boot argument seam differs")
    extra = " sheng-data-persist=2" + (" sheng-data-reset=1" if reset else "")
    result = data.replace(needle, needle[:-2] + extra.encode() + b'"\n', 1)
    parsed = tomllib.loads(result.decode())
    updated, = (item for item in parsed["entry"] if item["id"] == "xnu")
    entry["args"] = args + extra
    need(updated["args"] == entry["args"] and parsed == old, "unexpected boot argument change")
    return result


if __name__ == "__main__":
    from live import build_live

    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    p.add_argument("--enable", action="store_true")
    p.add_argument("--arkv", action="store_true", help="add the read-only container metadata probe")
    p.add_argument("--reset", action="store_true", help="reinitialize the overlay on every boot of this image")
    p.add_argument("--pass2", type=Path)
    args = p.parse_args()
    if args.reset and not args.enable:
        p.error("--reset requires --enable")
    if args.arkv and (not args.enable or args.reset):
        p.error("--arkv requires --enable without --reset")
    build_live(args.out.resolve(), args.enable, args.reset, args.pass2,
               SimpleNamespace(stage=stage, stage_commands=stage_commands, stage_args=stage_args),
               args.arkv)
