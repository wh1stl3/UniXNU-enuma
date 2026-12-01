#!/usr/bin/env python3
import pathlib
import runpy
import subprocess
import tempfile
import unittest

DEVICE = pathlib.Path(__file__).resolve().parents[2]
FROZEN = DEVICE / "candidates/shengufs-r64-source-20261129/Source"
BUILD = runpy.run_path(str(DEVICE / "candidates/enuma-data-store-20261201/build.py"))


class DataStoreCandidate(unittest.TestCase):
    def test_boot_arguments(self):
        data = (b'version = 1\n[[entry]]\nid = "xnu"\nargs = "-v native-ufs-root=1"\n'
                b'[[entry]]\nid = "reset"\ntype = "action"\n')
        self.assertEqual(BUILD["stage_args"](data, False), data)
        self.assertEqual(BUILD["stage_args"](data, True),
                         data.replace(b'native-ufs-root=1"', b'native-ufs-root=1 sheng-data-persist=2"'))
        with self.assertRaises(ValueError):
            BUILD["stage_args"](data.replace(b'native-ufs-root=1', b'sheng-data-persist=1'), True)

    def test_layout_and_initializer(self):
        source = BUILD["stage"]((FROZEN / "native/NativeUfs.cpp").read_text())
        start = source.index("      gPendingStoreGeometry = {")
        end = source.index("      };", start) + len("      };")
        initializer = source[start:end]
        test = (FROZEN / "headers/tests/RootLayout.cpp").read_text()
        for name in ("RootDiagnostics.h", "RootLayout.h"):
            test = test.replace(f'"../{name}"', f'"{FROZEN / "headers" / name}"')
        seam = "  bool result=findRootLayout(&layout,&why);\n"
        self.assertEqual(test.count(seam), 1)
        injected = """
  struct StoreGeometry {
    bool valid, ownerVerified, storeBound;
    uint64_t first, last, imageBytes, entriesLba;
    uint32_t headerCrc, entriesCrc, entryCount;
  } gPendingStoreGeometry = {};
  if (result && layout.manifestStatus == 0) {
    RootLayout *layoutPtr = &layout;
    RootLayout *layout = layoutPtr;
""" + initializer + """
  }
  assert(gPendingStoreGeometry.storeBound ==
         bool(XNU_ENUMA_DATA_STORE && result && status == 0));
"""
        test = test.replace(seam, seam + injected, 1)
        with tempfile.TemporaryDirectory(prefix="enuma-data-store-") as tmp:
            path = pathlib.Path(tmp) / "RootLayout.cpp"
            path.write_text(test)
            for enabled in (0, 1):
                binary = pathlib.Path(tmp) / f"layout-{enabled}"
                subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra",
                                "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                                f"-DXNU_ENUMA_DATA_STORE={enabled}", str(path), "-lcrypto",
                                "-o", str(binary)], check=True)
                subprocess.run([str(binary)], check=True)

    def test_locked_transport(self):
        source = BUILD["stage"]((FROZEN / "native/NativeUfs.cpp").read_text())
        start = source.index("namespace {\n#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER")
        stop = source.index("// One read-only window of the root image", start)
        windows = source[start:stop].replace('#include "EnumaStoreGeometry.inc"\n', "")
        start = source.index("    bool start (unsigned index) {", source.index("static void publishThread"))
        stop = source.index("    bool wait (unsigned index)", start)
        publication = source[start:stop]
        commands = BUILD["stage_commands"]((FROZEN / "headers/RootCommands.h").read_text())
        # Reuse the r64 media fixture's production headers, host state and backing.
        harness = (DEVICE / "scripts/tests/enuma_ufs_media_identity_host.cpp").read_text().split("struct Step {")[0]
        harness = harness.replace('"../../candidates/shengufs-r64-source-20261129/Source/headers/',
                                  f'"{FROZEN / "headers"}/')
        harness = harness.replace("struct Host {", "struct IOLock {};\nstruct Host {")
        harness = harness.replace("void *lock", "IOLock *lock")
        harness = harness.replace("struct Diagnostic {", """struct Diagnostic {
  const char *stage;
  unsigned publicationPhase, publicationWindow;
""")
        with tempfile.TemporaryDirectory(prefix="enuma-data-lock-") as tmp:
            path = pathlib.Path(tmp) / "store.cpp"
            path.write_text(harness + r"""
static IOLock transport;
static bool held, timeout, checkPoison;
static unsigned db, irq, submits, mmioReads, cacheOps, unlocks;
static uint64_t ticks;
static void (*afterUnlock)();
static const uint8_t *expected;
static std::array<uint8_t, kDmaBytes> before;
static bool verifyPreflight;

static void IOLockLock (IOLock *lock) { assert (lock == &transport && !held); held = true; }
static void IOLockUnlock (IOLock *lock) {
  assert (lock == &transport && held);
  if (checkPoison && submits) assert (gHost.poisoned && !gHost.ready);
  held = false;
  ++unlocks;
  if (afterUnlock && submits) {
    auto action = afterUnlock;
    afterUnlock = nullptr;
    action ();
  }
}
static uint32_t read32 (uintptr_t, unsigned offset) {
  assert (held && (offset == 0x58 || offset == 0x20));
  ++mmioReads;
  if (verifyPreflight) {
    assert (std::memcmp (arena, before.data (), sizeof (arena)) == 0);
    if (offset == 0x20) verifyPreflight = false;
  }
  return offset == 0x58 ? db : irq;
}
static void cacheInvalidate (const void *, size_t) { assert (held); ++cacheOps; }
static void cacheCivac (const void *, size_t) { assert (held); ++cacheOps; }
static uint64_t mach_absolute_time () { return ticks; }
static void IODelay (unsigned) { ticks += 100000; }
static void clock_interval_to_deadline (unsigned us, int, uint64_t *deadline) { *deadline = ticks + us; }
static IOReturn recordTransport (IOReturn status, uint32_t ocs) {
  assert (held);
  gRootDiagnostic.ocs = ocs;
  return status;
}
static void hostWrite (unsigned offset, uint32_t value) {
  assert (held && value == 1 && (offset == 0x20 || offset == 0x58));
  if (offset != 0x58) return;
  ++submits;
  const uint8_t *ucd = arena + kUcdOffset;
  if (ucd[16] == 0x2a) {
    assert (ucd[17] == 8 && gRootDiagnostic.lba == 737825 + (submits - 1) * 32);
    const unsigned bytes = ((unsigned (ucd[23]) << 8) | ucd[24]) * 4096;
    assert (bytes && bytes <= kDataMax);
    assert (std::memcmp (arena + kDataOffset, expected + (submits - 1) * kDataMax, bytes) == 0);
  } else {
    assert (ucd[16] == 0x28 || ucd[16] == 0x35);
  }
  if (timeout) { db = 1; return; }
  arena[kUcdOffset + kRspOffset] = 0x21;
  reinterpret_cast<uint32_t *> (arena)[2] = 0;
}

""" + commands + r"""
namespace UfsPlatform { enum class Policy { Sm8250Warm }; }
static const auto gActivePolicy = UfsPlatform::Policy::Sm8250Warm;
static bool PE_parse_boot_argn (const char *name, void *out, size_t) {
  if (std::strcmp (name, "sheng-data-persist")) return false;
  *static_cast<uint32_t *> (out) = 2;
  return true;
}
static uint32_t le32 (const uint8_t *) { assert (false); return 0; }
static uint32_t rootCrc32 (const void *, size_t, bool = false) { assert (false); return 0; }

""" + windows + r"""
enum class UfsRootPhase { Start };
static unsigned native_ufs_blocks_published;
static struct { unsigned count = 2; unsigned order[2] = {0, 1}; } gPublicationPlan;
struct NativeUfsBlock {
  bool fail = false;
  bool start (void *) {
    assert (!held && publishedStoreLock () == &transport);
    assert (native_ufs_store_open (65, nullptr, nullptr));
    return !fail;
  }
  const char *windowLabel () { return "OS"; }
};
static void *gPendingProvider;
static NativeUfsBlock *gPendingDevice[2];
template <class ...Args> static void IOLog (Args...) {}
struct PublishStart {
""" + publication + r"""
};

static const StoreGeometry geometry {true, true, true, 100, 1000033, 4096, 2, 0, 0, 1};
static void reset () {
  assert (!held);
  gHost = {0, arena, 0x100000, &transport, true, false};
  gStoreHostLock = nullptr;
  gStoreEpoch = 0;
  gStoreGeometry = {};
  gStoreOpen = false;
  gStoreFirst = gStoreBlocks = gStoreRegionFirst = gStoreRegionBlocks = 0;
  submits = mmioReads = cacheOps = unlocks = db = irq = 0;
  afterUnlock = nullptr;
  timeout = checkPoison = verifyPreflight = false;
  std::memset (arena, 0xa5, sizeof (arena));
  std::memcpy (before.data (), arena, sizeof (arena));
}
static void open () {
  publishStoreGeometry (geometry);
  uint64_t first;
  assert (native_ufs_store_open (65, &first, nullptr) && first == 737825);
}
int main () {
  std::vector<uint8_t> data (65 * 4096);
  for (unsigned i = 0; i < data.size (); ++i) data[i] = uint8_t (i / 4096);
  expected = data.data ();

  reset ();
  revokeStoreGeometry ();
  assert (!unlocks && !gStoreEpoch && !native_ufs_store_open (65, nullptr, nullptr));
  NativeUfsBlock device {true};
  gPendingDevice[1] = &device;
  gPendingStoreGeometry = geometry;
  assert (!PublishStart ().start (1));
  assert (gStoreEpoch == 1 && !gStoreGeometry.valid && !gStoreOpen && !gStoreRegionBlocks);
  assert (!native_ufs_store_write (0, 1, expected) && !mmioReads && !cacheOps && !submits);

  reset ();
  open ();
  assert (!native_ufs_store_write (UINT64_MAX, 1, expected));
  assert (!native_ufs_store_write (64, 2, expected));
  assert (!mmioReads && !cacheOps && !submits);
  verifyPreflight = true;
  assert (native_ufs_store_write (0, 65, expected) && !verifyPreflight && submits == 3);
  assert (native_ufs_store_sync () && submits == 4);
  assert (native_ufs_store_read (0, 1, data.data ()) && submits == 5);

  reset ();
  open ();
  afterUnlock = [] {
    revokeStoreGeometry ();
    // Synthetic reopening isolates epoch rejection from the closed-window gate.
    open ();
  };
  assert (!native_ufs_store_write (0, 65, expected) && gStoreEpoch == 1 && submits == 1);
  assert (gStoreOpen);

  for (unsigned fault = 0; fault < 2; ++fault) {
    reset ();
    open ();
    if (fault) irq = kUfsFatalStatus; else db = 1;
    verifyPreflight = true;
    assert (!native_ufs_store_write (0, 1, expected) && gHost.poisoned && !gHost.ready);
    assert (!submits && !cacheOps && std::memcmp (arena, before.data (), sizeof (arena)) == 0);
  }

  reset ();
  open ();
  timeout = checkPoison = true;
  assert (!native_ufs_store_write (0, 1, expected) && submits == 1 && !held);
  const unsigned accesses = mmioReads + cacheOps;
  assert (!native_ufs_store_write (0, 1, expected) && !native_ufs_store_sync ());
  assert (hostRead4k (0, 5, 1, data.data ()) != kIOReturnSuccess);
  assert (mmioReads + cacheOps == accesses && submits == 1 && db == 1);
}
""")
            binary = path.with_suffix("")
            subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-function", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                            "-DXNU_ENUMA_DATA_STORE=1", str(path), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_window_formula(self):
        source = (FROZEN / "native/NativeUfs.cpp").read_text()
        self.assertIn("uint64_t first = gStoreGeometry.last + 1 - reserve - blocks;", source)
        first, last = 2686976, 61880314
        reserve, blocks = 1024 * 256, 524186
        start = last + 1 - reserve - blocks
        self.assertEqual((start, start + blocks), (61093985, 61618171))
        root_end = first + 9382658048 // 4096
        self.assertLessEqual(first, start)
        self.assertLessEqual(root_end + 1024, start)
        self.assertLessEqual(start + blocks, last + 1)
        self.assertLessEqual(start + blocks, 61880315)


if __name__ == "__main__":
    unittest.main()
