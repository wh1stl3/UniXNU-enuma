# SPDX-License-Identifier: BSD-2-Clause-Patent
import difflib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import shutil
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
LIVE = DEVICE / "candidates/bootprogress-live-banner-20261128"
ARKV = DEVICE / "candidates/data-arkv-20261201/build.py"
REF = DEVICE / "out/bootprogress-lsw-exact-20261201-c"
REF_BOOT = "de489be86efa6e8e385a07d33c1ea8198efd6e40f492651058fba0051d69936e"
EXEC = DEVICE / "out/keystore-panel-20261127-r1"
EXEC_PINS = {
    "kern_exec.c": "2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c",
    "kern_exec.o": "f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de",
    "commands.json": "fb7fa42d142b4fa4c915430fd2897a7a0d3d5ff32d67659ffe0c81f700cc6265",
}
UFS = DEVICE / "out/ufs-sm8250-ustack-20261124-r64/objects"
RAM = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/libRamBlock.a"
RAM_SHA = "6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395"
RAM_BUILD = DEVICE / "out/ufs-sm8250-startroot-mode0-20261118-r1/self-check"
RAM_PINS = {
    "NativeRamBlock.cpp": "d8fc8fc54d382fca49a6ee05c01e702032b1c8bd88b906701258f25c031f12b9",
    "DirectDisk.h": "5ff2dd31787553182dc02ff7b8ff3478c8a268c2979763b52b72ca206a9d3f8c",
    "PersistOverlay.h": "d3de39a34bfeae5b2235a7bdde8653b658b395cd869300190c690e8b4f13616b",
    "SeedDisk.h": "d8a654529b5d56703bcf491c3834b407590995eebcb7a26004448990c200e4a0",
    "SparseDisk.h": "5ab6516488b7daaef88e788fffef17195e7d2f74746da2206c6d9ed3a63c8c74",
}
FLAGS = ("-DXNU_ENUMA_DATA_STORE=1", "-I", str(HERE))


def load(path):
    return json.loads(path.read_text())


def stage_ufs(text, one):
    text = one(text, '#include "TransferPoll.h"\n', '''#include "TransferPoll.h"
#include "store-report.h"
extern "C" {
uint32_t enuma_ds_report = DS_NOT_READY << DS_REASON;
uint64_t enuma_ds_open_pages;
uint32_t enuma_ds_present;
volatile uint32_t enuma_ufs_gate_diag[6];
}

static unsigned dsOpenReason (const char *reason)
{
  if (!strcmp (reason, "off")) return DS_OFF;
  if (!strcmp (reason, "root not owner-verified")) return DS_OWNER;
  if (!strcmp (reason, "store geometry not owner-bound")) return DS_GEOMETRY;
  if (!strcmp (reason, "size")) return DS_CAPACITY;
  if (!strcmp (reason, "window refused") || !strcmp (reason, "overlaps the root image")) return DS_RANGE;
  return DS_NOT_READY;
}

''')
    text = one(text, "  gStoreGeometry = geometry;\n",
               "  gStoreGeometry = geometry;\n"
               "  enuma_ds_set (1u << DS_BOUND, unsigned (geometry.storeBound) << DS_BOUND);\n")
    text = one(text, "  gStoreGeometry = {};\n",
               "  gStoreGeometry = {};\n"
               "  enuma_ds_set ((1u << DS_BOUND) | (15u << DS_REASON), DS_NOT_READY << DS_REASON);\n")
    begin = text.index("  StoreTransportGuard guard (publishedStoreLock ());\n",
                       text.index('extern "C" int native_ufs_store_open ('))
    end = text.index("#else", begin)
    opened = text[begin:end]
    opened = one(opened, '    if (why) *why = "no root layout";\n',
                 '    // Keep the upstream root gate reason if geometry was never published.\n'
                 '    if (why) *why = "no root layout";\n')
    opened = one(opened, "  if (why) *why = reason;\n",
                 "  enuma_ds_reason (ok ? DS_CLEAR : dsOpenReason (reason));\n"
                 "  if (why) *why = reason;\n")
    text = text[:begin] + opened + text[end:]
    text = one(text, "  return windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src);\n", """  const bool first = enuma_ds_write_begin ();
  const bool ok = windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src);
  if (ok) __atomic_fetch_add (&enuma_ufs_gate_diag[2], 1u, __ATOMIC_RELAXED);
  if (gRootDiagnostic.sense) enuma_ufs_gate_diag[5] = gRootDiagnostic.sense;
  if (first) enuma_ds_set (3u << DS_WRITE, (ok ? DS_OK : DS_FAIL) << DS_WRITE);
  return ok;
""")
    text = one(text,
               "  return guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&\n"
               "         storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;\n",
               "  const bool ok = guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&\n"
               "                  storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;\n"
               "  __atomic_fetch_add (&enuma_ufs_gate_diag[ok ? 3 : 4], 1u, __ATOMIC_RELAXED);\n"
               "  if (gRootDiagnostic.sense) enuma_ufs_gate_diag[5] = gRootDiagnostic.sense;\n"
               "  return ok;\n")
    text = one(text,
               '  IOLog ("NativeUfs: warm bring-up ready (dma=0x%llx',
               '  if (gHost.hc) {\n'
               '    enuma_ufs_gate_diag[0] = read32 (gHost.hc, 0x08);\n'
               '    enuma_ufs_gate_diag[1] = read32 (gHost.hc, 0x0e4);\n'
               '  }\n'
               '  IOLog ("NativeUfs: warm bring-up ready (dma=0x%llx')
    text = one(text, "  native_ufs_root_step = 1;\n  if (!hostBringUp (&why)) {\n",
               "  enuma_ds_begin (native_ufs_store_mode ());\n"
               "  native_ufs_root_step = 1;\n  if (!hostBringUp (&why)) {\n")
    text = one(text, "  native_ufs_root_failure = reason;\n", """  native_ufs_root_failure = reason;
  unsigned dsReason = DS_NOT_READY;
  if (!strcmp (reason, "GPT entries CRC") || !strcmp (reason, "GPT header CRC/revision"))
    dsReason = DS_CRC;
  else if (!strcmp (reason, "GPT usable range") || !strcmp (reason, "GPT partition bounds") ||
           !strcmp (reason, "GPT partition overlap"))
    dsReason = DS_RANGE;
  else if (!strcmp (reason, "GPT geometry") || !strcmp (reason, "GPT header") ||
           !strcmp (reason, "duplicate userdata partition") || !strcmp (reason, "no userdata partition"))
    dsReason = DS_GEOMETRY;
  else if (!strcmp (reason, "root manifest rejected")) dsReason = DS_MANIFEST;
  enuma_ds_reason (dsReason);
""")
    return text


def stage_ram(text, one):
    text = one(text, '#include "PersistOverlay.h"\n',
               '#include "PersistOverlay.h"\n#include "DirectPageCache.h"\n#include "store-report.h"\n')
    text = one(text, "  static constexpr uint32_t kStagePages = 32;\n",
               "  static constexpr uint32_t kStagePages = 128;\n"
               "  DirectPageCache<> *pageCache = nullptr;\n"
               "  uint8_t *pageCachePool = nullptr;\n")
    text = one(text, "    // A big seed (SeedDisk.h)",
               "    enuma_ds_begin(mode);\n    // A big seed (SeedDisk.h)")
    text = one(text, "    if (isBig && mode == 1) {\n",
               "    if (!mode) enuma_ds_reason(DS_OFF);\n"
               "    if (isBig && mode == 1) {\n"
               "      enuma_ds_reason(DS_UNSUPPORTED);\n")
    text = one(text, """  struct StoreOps {
    bool read(uint64_t b, uint32_t n, void *d) { __atomic_fetch_add(&native_data_persist_loaded, n, __ATOMIC_RELAXED); return native_ufs_store_read(b, n, d); }
    bool write(uint64_t b, uint32_t n, const void *s) { return native_ufs_store_write(b, n, s); }
    bool sync() { return native_ufs_store_sync(); }
  };
""", """  struct StoreOps {
    bool failed = false, readOK = false;
    DirectPageCache<> *cache = nullptr;
    uint64_t pageBase = 0, lastWriteBlock = 0;
    uint32_t lastWriteCount = 0;
    bool track(bool ok) { failed |= !ok; return ok; }
    bool read(uint64_t b, uint32_t n, void *d) {
      if (cache && b >= pageBase) {
        uint32_t i = 0;
        uint8_t *dst = static_cast<uint8_t *>(d);
        while (i < n) {
          if (const uint8_t *hit = cache->lookup(b + i)) {
            memcpy(dst + size_t(i) * 4096, hit, 4096);
            readOK = true;
            ++i;
            continue;
          }
          uint32_t run = 1;
          bool trailingHit = false;
          while (i + run < n) {
            if (const uint8_t *hit = cache->lookup(b + i + run)) {
              memcpy(dst + size_t(i + run) * 4096, hit, 4096);
              readOK = true;
              trailingHit = true;
              break;
            }
            ++run;
          }
          __atomic_fetch_add(&native_data_persist_loaded, run, __ATOMIC_RELAXED);
          const bool ok = track(native_ufs_store_read(b + i, run, dst + size_t(i) * 4096));
          readOK |= ok;
          if (!ok) return false;
          cache->putRange(b + i, run, dst + size_t(i) * 4096);
          i += run + (trailingHit ? 1 : 0);
        }
        return true;
      }
      __atomic_fetch_add(&native_data_persist_loaded, n, __ATOMIC_RELAXED);
      const bool ok = track(native_ufs_store_read(b, n, d));
      readOK |= ok;
      return ok;
    }
    bool write(uint64_t b, uint32_t n, const void *s) {
      if (cache && b >= pageBase) {
        lastWriteBlock = b;
        lastWriteCount = n;
        const bool ok = track(native_ufs_store_write(b, n, s));
        if (ok) {
          cache->putRange(b, n, s);
        } else {
          cache->invalidateRange(b, n);
          lastWriteCount = 0;
        }
        return ok;
      }
      const bool ok = track(native_ufs_store_write(b, n, s));
      if (!ok && cache && lastWriteCount) {
        cache->invalidateRange(lastWriteBlock, lastWriteCount);
        lastWriteCount = 0;
      }
      return ok;
    }
    bool sync() {
      const bool ok = track(native_ufs_store_sync());
      if (!ok && cache && lastWriteCount) {
        cache->invalidateRange(lastWriteBlock, lastWriteCount);
        lastWriteCount = 0;
      }
      return ok;
    }
  };
""")
    text = one(text, "        native_data_persist_header = static_cast<uint32_t>(overlay.header);\n",
               """        if (result == persist::Open::Kept && mode == 2 && !ops.failed) {
          uint32_t autoInit = 0;
          PE_parse_boot_argn("sheng-data-auto-init", &autoInit, sizeof(autoInit));
          if ((autoInit >= 1 && overlay.header == 1) || (autoInit == 2 && overlay.header == 3)) {
            IOLog("NativeRamBlock: auto-initializing persistent store (header=%d, mode=%u)\\n",
                  overlay.header, autoInit);
            result = overlay.open(ops, pages, seedHash, false, overlayBits, true);
          }
        }
        native_data_persist_header = static_cast<uint32_t>(overlay.header);
""")
    text = one(text, "            NativeRamBlock *self;\n",
               "            NativeRamBlock *self;\n            unsigned failure = DS_FMT;\n")
    text = one(text, "                if (!fresh) return false;\n",
               "                if (!fresh) { failure = DS_ALLOC; return false; }\n")
    text = one(text, "            // A partly restored disk", """            enuma_ds_overlay(DS_BAD, ops.failed ? DS_IO : load.failure);
            // A partly restored disk""")
    text = one(text, "        native_data_persist_gpt_after = native_ufs_store_gpt_check();\n",
               """        if (overlay.active && result == persist::Open::Fresh)
          enuma_ds_open(DS_RESET, overlay.generation, overlay.present);
        else if (overlay.active && result == persist::Open::Resumed)
          enuma_ds_open(DS_RESUMED, overlay.generation, overlay.present);
        else if (result == persist::Open::Failed)
          enuma_ds_overlay(DS_BAD, !overlayBits || !stage ? DS_ALLOC : ops.failed ? DS_IO : DS_FMT);
        else if (overlay.header == 2) enuma_ds_overlay(DS_BAD, DS_FMT);
        else if (result == persist::Open::Kept) enuma_ds_overlay(DS_KEPT, DS_CLEAR);
        native_data_persist_gpt_after = native_ufs_store_gpt_check();
        if (direct && !pageCache) {
          pageCache = static_cast<DirectPageCache<> *>(IOMallocZero(sizeof(DirectPageCache<>)));
          pageCachePool = pageCache ? static_cast<uint8_t *>(IOMalloc(DirectPageCache<>::kPoolBytes)) : nullptr;
          if (pageCache && pageCachePool) {
            pageCache->init(pageCachePool);
          } else {
            if (pageCachePool) { IOFree(pageCachePool, DirectPageCache<>::kPoolBytes); pageCachePool = nullptr; }
            if (pageCache) { IOFree(pageCache, sizeof(DirectPageCache<>)); pageCache = nullptr; }
          }
        }
""")
    text = one(text, "      if(storeError){\n", """      if(storeError){
        enuma_ds_reason(DS_IO);
""")
    text = one(text, "      if(write && actual){", """      if (write && actual == bytes && !storeError) enuma_ds_pages(overlay.present);
      if (!write && actual == bytes && store.readOK && !directFailed && !native_data_persist_writes)
        enuma_ds_set(1u << DS_READ, 1u << DS_READ);
      if(write && actual){""")
    text = one(text, "      StoreOps store;bool storeError=false;\n",
               "      StoreOps store;\n"
               "      store.cache = pageCache;\n"
               "      store.pageBase = 1 + persist::bitmapBlocks(overlay.pages);\n"
               "      bool storeError = false;\n")
    text = one(text, "  if (stage) { IOFree(stage, kStagePages * persist::kBlock); stage = nullptr; }\n",
               "  if (stage) { IOFree(stage, kStagePages * persist::kBlock); stage = nullptr; }\n"
               "  if (pageCachePool) { IOFree(pageCachePool, DirectPageCache<>::kPoolBytes); pageCachePool = nullptr; }\n"
               "  if (pageCache) { IOFree(pageCache, sizeof(DirectPageCache<>)); pageCache = nullptr; }\n")
    return text


def stage_panel(text, one, arkv=False):
    text = one(text, '#include "live-raster.h"\n',
               '#include "live-raster.h"\n#define ENUMA_DS_RENDER 1\n'
               '#include "store-report.h"\n#include "persist-count.h"\n')
    text = one(text, "\tpanel_bb_reports(page);\n",
               "\tpanel_bb_reports(page);\n"
               "\tenuma_ds_row(page->main[43].text, PANEL_COLS);\n"
               "\tpage->main[43].fg = PANEL_WHITE;\n"
               "\tenuma_pc_row(page->main[44].text, PANEL_COLS);\n"
               "\tpage->main[44].fg = PANEL_WHITE;\n")
    text = one(text, "\tenuma_live_log_lines();\n",
               "\tenuma_live_log_lines();\n"
               "\tenuma_ds_row(enuma_live_rows[10], LIVE_COLS);\n"
               "\tenuma_pc_row(enuma_live_rows[11], LIVE_COLS);\n")
    if arkv:
        text = one(text, '#include "persist-count.h"\n',
                   '#include "persist-count.h"\n#include "EnumaDataArkvPanel.h"\n')
        text = one(text, "\tpage->main[44].fg = PANEL_WHITE;\n",
                   "\tpage->main[44].fg = PANEL_WHITE;\n"
                   "\tenuma_arkv_row(page->main[45].text, PANEL_COLS);\n"
                   "\tpage->main[45].fg = PANEL_WHITE;\n")
        text = one(text, "\tenuma_pc_row(enuma_live_rows[11], LIVE_COLS);\n",
                   "\tenuma_pc_row(enuma_live_rows[11], LIVE_COLS);\n"
                   "\tenuma_arkv_row(enuma_live_rows[12], LIVE_COLS);\n")
    return text


def stage_raster(text, one, arkv=False):
    return one(text, "LIVE_DIAG_ROWS = 10", f"LIVE_DIAG_ROWS = {12 + arkv}")


def stage_exec(text, one, arkv=False):
    text = one(text, "\nvoid\nload_init_program(proc_t p)\n",
               '\n#if XNU_ENUMA_DATA_STORE\n#include "persist-count.inc"\n#endif\n'
               "\nvoid\nload_init_program(proc_t p)\n")
    anchor = '\tif (data_error) panic("offline scratch Data mount failed: %d", data_error);\n'
    hooks = "#if XNU_ENUMA_DATA_STORE\n\tenuma_persist_count(native_owner_data_device);\n#endif\n"
    if arkv:
        hooks += ("\textern void enuma_data_arkv(dev_t);\n\tenuma_data_arkv(native_owner_data_device);\n"
                  "\textern void enuma_data_ark(dev_t);\n\tenuma_data_ark(native_owner_data_device);\n")
    return one(text, anchor, anchor + hooks)


def load_live():
    spec = importlib.util.spec_from_file_location("live_banner_baseline", LIVE / "build.py")
    live = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(live)
    return live


def report_test_command(live, banner, raster, arkv=False):
    out = live.OUT
    live.stage_trace_test()
    scaffold = (LIVE / "test-live-trace.c").read_text().split("static void\ntest_roots", 1)[0]
    dimensions, = (line for line in raster.splitlines() if line.startswith("enum { LIVE_DIAG_ROWS"))
    scaffold = live.one(scaffold, "enum { LIVE_DIAG_ROWS = 10, LIVE_ROWS = 22, LIVE_COLS = 120 };",
                        dimensions)
    rows = banner.split("\tenuma_live_log_lines();\n", 1)[1].splitlines()[:2 + arkv]
    (out / "test-store-live.inc").write_text(
        scaffold + "static void fill_reports(void)\n{\n" + "\n".join(rows) + "\n}\n")
    return ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-pie", "-no-pie",
             "-I", out, "-I", live.XNU_HEADERS, "-I", LIVE, "-I", DEVICE / "package",
             f"-DXNU_ENUMA_DATA_ARKV={int(arkv)}", HERE / "test-report.c",
            "-o", out / "test-store-report"]


class Overlay:
    def __init__(self, live, transforms, reset, arkv):
        self.live = live
        self.transforms = transforms
        self.reset = reset
        self.arkv = arkv
        self.out = live.OUT
        self.r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))
        self.objects = ()

    def config(self, data):
        return self.transforms.stage_args(data, True, self.reset)

    def compile_ufs(self, base, env, enabled):
        r, out = self.r, self.out
        frozen = DEVICE / r["SNAPSHOT"]
        pins = load(frozen / "input-pins.json")
        cc = load(frozen / "compile-command.json")
        r["validate_inputs"](frozen, pins)
        r["require_hash"](UFS / "libShengUfs.a", pins["expected_archive_sha256"])
        source = out / "Source"
        shutil.copytree(frozen / "Source", source)
        for rel, transform in (("native/NativeUfs.cpp", self.transforms.stage),
                               ("headers/RootCommands.h", self.transforms.stage_commands)):
            path = source / rel
            before = path.read_text()
            after = transform(before)
            if enabled and path.name == "NativeUfs.cpp":
                after = stage_ufs(after, self.live.one)
            path.write_text(after)
            (out / (path.stem + ".diff")).write_text("".join(difflib.unified_diff(
                before.splitlines(True), after.splitlines(True), "base/" + rel, "overlay/" + rel)))
        obj, dep = out / "NativeUfs.o", out / "NativeUfs.d"
        args = r["compiler_command"](cc, pins, source, obj, dep)
        build_env = {**env, **r["clean_environment"](), "PATH": env["PATH"]}
        base.run("compile-store-ufs", args + list(FLAGS if enabled else ()), cwd=cc["cwd"], env=build_env)
        if not enabled:
            r["check_dependencies"](dep, cc["cwd"], pins, source)
            r["require_hash"](obj, pins["expected_object_sha256"])
        archive = out / "libShengUfs.a"
        base.run("archive-store-ufs", [pins["tools"]["ar"]["path"], "rcsD", archive, obj], env=env)
        if not enabled:
            r["require_hash"](archive, pins["expected_archive_sha256"])
        os.utime(archive, (self.live.EPOCH, self.live.EPOCH))
        return archive

    def stage(self, base, env):
        live, out = self.live, self.out
        for name, digest in EXEC_PINS.items():
            self.r["require_hash"](EXEC / name, digest)
        (out / "exec").mkdir()
        exec_src, exec_obj = out / "exec/kern_exec.c", out / "kern_exec.o"
        for pattern in ("*.h", "*.inc"):
            for path in EXEC.glob(pattern):
                shutil.copyfile(path, exec_src.parent / path.name)
        exec_src.write_text(stage_exec((EXEC / exec_src.name).read_text(), live.one, self.arkv))
        exec_cc = load(EXEC / "commands.json")["compile-kern_exec.o"]
        live.replay(base, "compile-persist-kern_exec.o", exec_cc,
                    [(EXEC / exec_src.name, exec_src), (EXEC / exec_obj.name, exec_obj)], env,
                    (*FLAGS, "-iquote", EXEC, f"-ffile-prefix-map={out}=."))
        os.utime(exec_obj, (live.EPOCH, live.EPOCH))
        self.objects = ((EXEC / exec_obj.name, exec_obj),)
        if self.arkv:
            objects = runpy.run_path(str(ARKV))["compile_probe"](live, base, env, exec_cc, EXEC)
            self.objects = ((EXEC / exec_obj.name, "\n".join(map(str, (exec_obj, *objects)))),)
        archive = self.compile_ufs(base, env, True)
        src = out / "NativeRamBlock.cpp"
        for name, digest in RAM_PINS.items():
            self.r["require_hash"](RAM_BUILD / "ram-merged" / name, digest)
            shutil.copyfile(RAM_BUILD / "ram-merged" / name, out / name)
        self.r["require_hash"](RAM_BUILD / "result.json",
            "5bf9674f9488d46295ea4cb390650b9eb3b6ea231c1eb959f243ab052cc59c76")
        self.r["require_hash"](RAM, RAM_SHA)
        src.write_text(stage_ram(src.read_text(), live.one))
        cc, = (cmd for cmd in load(RAM_BUILD / "result.json")["commands"]
               if cmd["tag"] == "compile-ramblock-arm64")
        ram_obj = out / "NativeRamBlock.o"
        live.replay(base, "compile-store-ram", cc,
                    [(RAM_BUILD / "ram-merged/NativeRamBlock.cpp", src),
                     (RAM_BUILD / "NativeRamBlock.o", ram_obj)],
                    env, (*FLAGS, f"-ffile-prefix-map={out}=."))
        ram_archive = out / RAM.name
        shutil.copyfile(RAM, ram_archive)
        base.run("archive-store-ram", ["llvm-ar", "rD", ram_archive, ram_obj], env=env)
        os.utime(ram_archive, (live.EPOCH, live.EPOCH))

        banner = out / "live-banner.inc"
        banner_text = stage_panel(banner.read_text(), live.one, self.arkv)
        banner.write_text(banner_text)
        raster = out / "live-raster.h"
        raster_text = stage_raster(raster.read_text(), live.one, self.arkv)
        raster.write_text(raster_text)
        host_env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
        base.run("compile-test-store-report",
                 report_test_command(live, banner_text, raster_text, self.arkv), env=host_env)
        base.run("test-store-report", [out / "test-store-report"], env=host_env)
        flags = (*FLAGS, "-I", str(DEVICE / "package")) if self.arkv else FLAGS
        return flags, ((UFS / archive.name, archive), (RAM, ram_archive))


def build_live(out, enabled, reset, first, transforms, arkv):
    live = load_live()
    live.need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    live.need(first is None or enabled, "pass2 requires --enable and a fresh output")
    live.OUT, live.PASS2 = out, False
    out.mkdir()
    (out / "tmp").mkdir()
    live.EXTRACT = Path(tempfile.mkdtemp(prefix="extract-", dir=out / "tmp"))
    overlay = Overlay(live, transforms, reset, arkv)
    result = live.build(overlay if enabled else None)
    config = tomllib.loads((live.EXTRACT / "boot-unixnu.toml").read_text())
    entry, = (item for item in config["entry"] if item["id"] == "xnu")
    args = [token for token in entry["args"].split()
            if token.split("=", 1)[0] in {"sheng-data-persist", "sheng-data-reset"}]
    expected = ["sheng-data-persist=2"] if enabled else []
    if reset:
        expected.append("sheng-data-reset=1")
    live.need(args == expected, "unexpected embedded Data store boot arguments")
    if not enabled:
        base = live.helper()
        base.records.update(load(out / "commands.json"))
        overlay.compile_ufs(base, base.linux_env(), False)
        live.need(result["boot"]["sha256"] == REF_BOOT, "disabled boot differs from live-banner baseline")
        live.need(live.sha(out / "video_console.o") == live.sha(REF / "video_console.o"),
                  "disabled panel object differs from live-banner baseline")
    names = ["NativeUfs.o", "libShengUfs.a", "video_console.o", "native.macho", "prelink.macho",
             "payload.img", "boot.img"]
    if enabled:
        names += ["NativeRamBlock.o", "libRamBlock.a", "kern_exec.o"]
    if arkv:
        names += ["EnumaDataArkv.o", "EnumaDataArkMetadata.o"]
    base = live.helper()
    base.records.update(load(out / "commands.json"))
    runpy.run_path(str(ARKV))["check_link"](live, base, base.linux_env(), enabled, arkv)
    result = dict(enabled=enabled, reset=reset, store_args=args, manifest=result,
                   hashes={name: live.sha(out / name) for name in names})
    if arkv:
        result["arkv"] = True
    if first:
        live.need(result == load(first / "result.json"), "pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
