#!/usr/bin/env python3
import hashlib
import json
import pathlib
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

DEVICE = pathlib.Path(__file__).resolve().parents[2]
FROZEN = DEVICE / "candidates/shengufs-r64-source-20261129/Source"
CANDIDATE = DEVICE / "candidates/enuma-data-store-20261201"
BUILD = runpy.run_path(str(CANDIDATE / "build.py"))


class DataStoreCandidate(unittest.TestCase):
    def test_buildkit_component_graph(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        core = json.loads((DEVICE / "profiles/enuma-core/profile.json").read_text())
        self.assertEqual(profile["status"], "blocked")
        headers = profile["nodes"]["headers"]
        core_headers = core["nodes"]["headers"]
        self.assertEqual(headers["outputs"], core_headers["outputs"])
        for item in core_headers["inputs"]:
            self.assertIn(item, headers["inputs"])
        self.assertIn(str(DEVICE / "profiles/enuma/headers.py"), headers["command"])
        support = profile["nodes"]["link-support"]
        self.assertEqual([item["node"] for item in support["inputs"] if "node" in item],
                         ["store-ufs", "store-ramblock", "keystore", "arkv-objects",
                          "ipc-object", "mach-msg-object", "debug-object", "vm-fault-object",
                          "bsd-init-object", "kdebug-object", "kern-exit-object", "ubc-object",
                          "vm-unix-object", "oskext-object", "io-user-client-object",
                          "iokit-bsd-init-object", "pe-init-object", "sys-ulock-object"])
        self.assertEqual(len(support["outputs"]), 27)

    def test_buildkit_ufs_staging(self):
        adapter = runpy.run_path(str(DEVICE / "profiles/enuma/store-ufs.py"))
        expected = {
            "native/NativeUfs.cpp": "42a88200de7fdfdb70dd62c688fb3db8c7e7b028837162ae5fd56e41f967bafa",
            "headers/RootCommands.h": "c9a5ffb38802679db0184bc8211ccad6b16e5fce97b705cb4de3897df74f0b8a",
        }
        with tempfile.TemporaryDirectory(prefix="enuma-ufs-stage-") as tmp:
            source = pathlib.Path(tmp)
            for name in expected:
                target = source / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(FROZEN / name, target)
            adapter["stage"](source)
            for name, sha in expected.items():
                self.assertEqual(hashlib.sha256((source / name).read_bytes()).hexdigest(), sha)

    def test_buildkit_object_command_retarget(self):
        adapter = runpy.run_path(str(DEVICE / "profiles/enuma/arkv-objects.py"))
        with tempfile.TemporaryDirectory(prefix="enuma-arkv-command-") as tmp:
            case = pathlib.Path(tmp)
            cwd = case / "directory with spaces"
            original = ["clang", "-xc", "old.c", "-o", "old.o", "-MF", "old.d"]
            (case / "command.txt").write_text(f"cd {shlex.quote(str(cwd))}\n{shlex.join(original)}\n")
            source, obj = case / "new.c", case / "new.o"
            result_cwd, command = adapter["recorded_command"](case, source, obj)
            self.assertEqual(result_cwd, str(cwd))
            self.assertEqual(command, ["clang", "-xc", str(source), "-o", str(obj),
                                       "-MF", str(obj.with_suffix(".d"))])

    def test_buildkit_support_manifest(self):
        adapter = runpy.run_path(str(DEVICE / "profiles/enuma/link-support.py"))
        with tempfile.TemporaryDirectory(prefix="enuma-support-") as tmp:
            root = pathlib.Path(tmp)
            groups = {}
            for group, names in adapter["GROUPS"].items():
                inputs = root / group
                inputs.mkdir()
                groups[group] = []
                for name in names:
                    path = inputs / name
                    path.write_bytes((group + "/" + name).encode())
                    groups[group].append(path)
            output = root / "result"
            adapter["build"](output, groups)
            manifest = json.loads((output / "components.json").read_text())
            self.assertEqual(manifest["scope"], "candidate-components")
            self.assertIs(manifest["link_closure_complete"], False)
            self.assertEqual(len(manifest["files"]), 26)
            for item in manifest["files"]:
                self.assertEqual(item["sha256"],
                                 hashlib.sha256((output / item["name"]).read_bytes()).hexdigest())

    def test_boot_arguments(self):
        data = (b'version = 1\n[[entry]]\nid = "xnu"\nargs = "-v native-ufs-root=1"\n'
                b'[[entry]]\nid = "reset"\ntype = "action"\n')
        self.assertEqual(BUILD["stage_args"](data, False), data)
        self.assertEqual(BUILD["stage_args"](data, True),
                         data.replace(b'native-ufs-root=1"', b'native-ufs-root=1 sheng-data-persist=2"'))
        self.assertEqual(BUILD["stage_args"](data, True, True),
                         data.replace(b'native-ufs-root=1"',
                                      b'native-ufs-root=1 sheng-data-persist=2 sheng-data-reset=1"'))
        with self.assertRaises(ValueError):
            BUILD["stage_args"](data.replace(b'native-ufs-root=1', b'sheng-data-persist=1'), True)
        with self.assertRaises(ValueError):
            BUILD["stage_args"](data.replace(b'native-ufs-root=1', b'sheng-data-reset=2'), True)
        with self.assertRaisesRegex(ValueError, "--reset requires --enable"):
            BUILD["stage_args"](data, False, True)
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "absent"
            result = subprocess.run([sys.executable, "-B", CANDIDATE / "build.py", out, "--reset"],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("--reset requires --enable", result.stderr)
            self.assertFalse(out.exists())
            for flags in (["--arkv"], ["--arkv", "--enable", "--reset"]):
                result = subprocess.run([sys.executable, "-B", CANDIDATE / "build.py", out, *flags],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn("--arkv requires --enable without --reset", result.stderr)
                self.assertFalse(out.exists())

    def test_report_and_live_trace(self):
        tools = runpy.run_path(str(CANDIDATE / "live.py"))
        live = tools["load_live"]()
        baseline = tools["LIVE"]
        with tempfile.TemporaryDirectory(prefix="enuma-data-report-") as tmp:
            live.OUT = pathlib.Path(tmp)
            runpy.run_path(str(baseline / "trace-stage.py"))["stage"](
                DEVICE, live.OUT, live.need, live.one)
            for arkv in (False, True):
                banner = tools["stage_panel"]((baseline / "live-banner.inc").read_text(), live.one, arkv)
                raster = tools["stage_raster"]((baseline / "live-raster.h").read_text(), live.one, arkv)
                self.assertIn("enuma_pc_row(page->main[44].text, PANEL_COLS);", banner)
                self.assertEqual("enuma_arkv_row(page->main[45].text, PANEL_COLS);" in banner, arkv)
                command = tools["report_test_command"](live, banner, raster, arkv)
                subprocess.run(command, check=True)
                subprocess.run([live.OUT / "test-store-report"], check=True)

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
        target = (FROZEN / "headers/RootWarmTarget.h").read_text()
        start = target.index("  __attribute__((noinline)) bool allocate ()")
        allocate = target[start:target.index("  uint64_t contiguous ()", start)]
        start = source.index("struct UfsHost {")
        host = source[start:source.index("\n\n", start)]
        # Reuse the r64 media fixture's headers and diagnostic types.
        harness = (DEVICE / "scripts/tests/enuma_ufs_media_identity_host.cpp").read_text().split("struct Step {")[0]
        harness = harness.replace('"../../candidates/shengufs-r64-source-20261129/Source/headers/',
                                  f'"{FROZEN / "headers"}/')
        harness = harness[:harness.index("alignas(64) static uint8_t arena")]
        harness = harness[:harness.index("struct Host {")] + harness[harness.index("struct Diagnostic {"):]
        harness = harness.replace("struct Diagnostic {", """struct Diagnostic {
  const char *stage;
  unsigned publicationPhase, publicationWindow;
""")
        with tempfile.TemporaryDirectory(prefix="enuma-data-lock-") as tmp:
            path = pathlib.Path(tmp) / "store.cpp"
            path.write_text(harness + r"""
struct IOLock {};
struct IOMemoryMap;
template <class T> struct OSSharedPtr {};
using IOOptionBits = unsigned;
enum { kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2, kIOMemoryMapperNone = 4 };
static void *kernel_task;
static IOLock transport;
static IOLock *IOLockAlloc () { return &transport; }
static unsigned allocations, releases;
static constexpr uint64_t physicalBase = 0x100000;
struct IOBufferMemoryDescriptor {
  alignas(4096) uint8_t bytes[kDmaBytes];
  static IOBufferMemoryDescriptor *inTaskWithOptions (void *task, unsigned options, size_t size, size_t align) {
    assert (task == kernel_task && size == kDmaBytes && align == 4096);
    assert (options == (kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone));
    ++allocations;
    return new IOBufferMemoryDescriptor;
  }
  void *getBytesNoCopy () { return bytes; }
  uint64_t getPhysicalSegment (size_t offset, uint64_t *length, unsigned options) {
    assert (!offset && options == kIOMemoryMapperNone);
    *length = sizeof (bytes);
    return physicalBase;
  }
  void release () { ++releases; delete this; }
};
""" + host + r"""
struct WarmAllocation {
  uint64_t physicalBytes = 0;
""" + allocate + r"""
};

enum class Completion { Success, Stuck, ClearsWithoutOcs, ClearsAfterTimeout };
static Completion completion;
static bool held, checkPoison;
static unsigned db, irq, doorbellWrites, mmioReads, mmioWrites, civacs, invalidates, unlocks;
static uint64_t ticks;
static void (*afterUnlock)();
static const uint8_t *expected;
static std::array<uint8_t, kDmaBytes> before;
static bool verifyPreflight;

static auto ioCounts () {
  return std::array {civacs, invalidates, mmioReads, mmioWrites, doorbellWrites, gRootDiagnostic.command};
}
static bool noIo () { return ioCounts () == decltype (ioCounts ()) {}; }

static void IOLockLock (IOLock *lock) { assert (lock == &transport && !held); held = true; }
static void IOLockUnlock (IOLock *lock) {
  assert (lock == &transport && held);
  if (checkPoison && doorbellWrites) assert (gHost.poisoned && !gHost.ready);
  held = false;
  ++unlocks;
  if (afterUnlock && doorbellWrites) {
    auto action = afterUnlock;
    afterUnlock = nullptr;
    action ();
  }
}
static uint32_t read32 (uintptr_t, unsigned offset) {
  assert (held && (offset == 0x58 || offset == 0x20));
  ++mmioReads;
  if (verifyPreflight) {
    assert (std::memcmp (gHost.virt, before.data (), before.size ()) == 0);
    if (offset == 0x20) verifyPreflight = false;
  }
  return offset == 0x58 ? db : irq;
}
static void cacheInvalidate (const void *, size_t) { assert (held); ++invalidates; }
static void cacheCivac (const void *, size_t) { assert (held); ++civacs; }
static uint64_t mach_absolute_time () { return ticks; }
static void IODelay (unsigned) {
  ticks += 100000;
  if (completion == Completion::ClearsWithoutOcs) db = 0;
}
static void clock_interval_to_deadline (unsigned us, int, uint64_t *deadline) { *deadline = ticks + us; }
static IOReturn recordTransport (IOReturn status, uint32_t ocs) {
  assert (held);
  gRootDiagnostic.result = status;
  gRootDiagnostic.ocs = ocs;
  return status;
}
static void hostWrite (unsigned offset, uint32_t value) {
  assert (held && value == 1 && (offset == 0x20 || offset == 0x58));
  ++mmioWrites;
  if (offset != 0x58) return;
  ++doorbellWrites;
  uint8_t *arena = gHost.virt;
  const uint8_t *ucd = arena + kUcdOffset;
  if (ucd[16] == 0x2a) {
    assert (ucd[17] == 8 && gRootDiagnostic.lba == 737825 + (doorbellWrites - 1) * 32);
    const unsigned bytes = ((unsigned (ucd[23]) << 8) | ucd[24]) * 4096;
    assert (bytes && bytes <= kDataMax);
    assert (std::memcmp (arena + kDataOffset, expected + (doorbellWrites - 1) * kDataMax, bytes) == 0);
  } else {
    assert (ucd[16] == 0x28 || ucd[16] == 0x35);
  }
  if (completion != Completion::Success) { db = 1; return; }
  arena[kUcdOffset + kRspOffset] = 0x21;
  reinterpret_cast<uint32_t *> (arena)[2] = 0;
}

""" + commands + f'\n#include "{FROZEN / "headers/RootWindowRead.h"}"\n' + r"""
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
static void disposeFixtureBacking () {
  gHost.dma->release ();
  gHost.dma = nullptr;
}
static void reset () {
  assert (!held);
  if (gHost.dma) disposeFixtureBacking ();
  gHost = {};
  WarmAllocation allocation;
  assert (allocation.allocate () && allocation.physicalBytes == kDmaBytes);
  gHost.ready = true;
  gRootDiagnostic = {};
  gStoreHostLock = nullptr;
  gStoreEpoch = 0;
  gStoreGeometry = {};
  gStoreOpen = false;
  gStoreFirst = gStoreBlocks = gStoreRegionFirst = gStoreRegionBlocks = 0;
  doorbellWrites = mmioReads = mmioWrites = civacs = invalidates = unlocks = db = irq = 0;
  ticks = 0;
  afterUnlock = nullptr;
  completion = Completion::Success;
  checkPoison = verifyPreflight = false;
  std::memset (gHost.virt, 0xa5, kDmaBytes);
  std::memcpy (before.data (), gHost.virt, before.size ());
}
static void open () {
  publishStoreGeometry (geometry);
  uint64_t first;
  assert (native_ufs_store_open (65, &first, nullptr) && first == 737825);
}
static void checkQuarantined (Completion mode, const uint8_t *a) {
  reset ();
  open ();
  const auto live = std::array {allocations, releases};
  auto *const owner = gHost.dma;
  expected = a;
  completion = mode;
  checkPoison = true;
  assert (!native_ufs_store_write (0, 1, a) && !held);
  assert (doorbellWrites == 1 && gRootDiagnostic.command == 1 && gRootDiagnostic.dbSeen == 1);
  assert (gRootDiagnostic.result == kIOReturnTimeout && gRootDiagnostic.ocs == 15);
  assert (gHost.poisoned && !gHost.ready && gStoreOpen && hostInWindowLocked (737825, 1));
  assert (db == (mode == Completion::ClearsWithoutOcs ? 0U : 1U));
  assert ((invalidates != 0) == (mode == Completion::ClearsWithoutOcs));
  assert ((std::array {allocations, releases} == live));
  assert (allocations == releases + 1 && gHost.dma == owner);
  auto *const virt = gHost.virt;
  const auto phys = gHost.phys;
  assert (virt == owner->getBytesNoCopy () && phys == physicalBase);
  const auto counts = ioCounts ();
  std::array<uint8_t, kDmaBytes> snapshot;
  std::memcpy (snapshot.data (), virt, snapshot.size ());
  if (mode == Completion::ClearsAfterTimeout) db = 0;
  const auto assertUnchanged = [&] {
    assert (!held && gHost.poisoned && !gHost.ready);
    assert (db == (mode == Completion::Stuck ? 1U : 0U));
    assert ((std::array {allocations, releases} == live));
    assert (gHost.dma == owner && gHost.virt == virt && gHost.phys == phys);
    assert (ioCounts () == counts);
    assert (std::memcmp (virt, snapshot.data (), snapshot.size ()) == 0);
  };

  std::array<uint8_t, 4096> b;
  b.fill (0x5a);
  assert (std::memcmp (snapshot.data () + kDataOffset, a, b.size ()) == 0);
  assert (std::memcmp (a, b.data (), b.size ()) != 0);
  assert (!native_ufs_store_write (0, 1, b.data ()));
  assertUnchanged ();
  assert (!native_ufs_store_sync ());
  assertUnchanged ();
  struct RootRead {
    bool locked = false;
    void lock () { assert (!locked); locked = true; }
    void unlock () { assert (locked); locked = false; }
    IOReturn read (uint64_t lba, uint32_t blocks, void *out) {
      assert (locked && lba == 5 && blocks == 1);
      return hostRead4k (0, lba, blocks, out);
    }
    IOReturn verify (uint64_t, const void *, size_t) { assert (false); return kIOReturnError; }
    uint64_t copy (uint64_t, const void *, uint64_t) { assert (false); return 0; }
  } root;
  const auto result = ufsReadWindow (root, 5 * 4096, 4096, 0, 8, b.data ());
  assert (result.status == kIOReturnBadArgument && !result.done && !root.locked);
  assertUnchanged ();

  // Only the host fixture releases the owner, after all quarantine checks.
  disposeFixtureBacking ();
  assert (releases == live[1] + 1 && releases == allocations);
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
  assert (!native_ufs_store_write (0, 1, expected) && noIo ());

  reset ();
  open ();
  assert (!native_ufs_store_write (UINT64_MAX, 1, expected));
  assert (!native_ufs_store_write (64, 2, expected));
  assert (noIo ());
  verifyPreflight = true;
  assert (native_ufs_store_write (0, 65, expected) && !verifyPreflight && doorbellWrites == 3);
  assert (native_ufs_store_sync () && doorbellWrites == 4);
  assert (native_ufs_store_read (0, 1, data.data ()) && doorbellWrites == 5);

  reset ();
  open ();
  afterUnlock = [] {
    revokeStoreGeometry ();
    // Synthetic reopening isolates epoch rejection from the closed-window gate.
    open ();
  };
  assert (!native_ufs_store_write (0, 65, expected) && gStoreEpoch == 1 && doorbellWrites == 1);
  assert (gStoreOpen);

  for (unsigned fault = 0; fault < 2; ++fault) {
    reset ();
    open ();
    if (fault) irq = kUfsFatalStatus; else db = 1;
    verifyPreflight = true;
    assert (!native_ufs_store_write (0, 1, expected) && gHost.poisoned && !gHost.ready);
    assert (!doorbellWrites && !mmioWrites && !civacs && !invalidates);
    assert (std::memcmp (gHost.virt, before.data (), before.size ()) == 0);
  }

  for (auto mode : {Completion::Stuck, Completion::ClearsWithoutOcs, Completion::ClearsAfterTimeout})
    checkQuarantined (mode, data.data ());
}
""")
            binary = path.with_suffix("")
            subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-function", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-fno-pie", "-no-pie",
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
