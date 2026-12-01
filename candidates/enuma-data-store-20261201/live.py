# SPDX-License-Identifier: BSD-2-Clause-Patent
import difflib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import shutil
import tempfile

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
LIVE = DEVICE / "candidates/bootprogress-live-banner-20261128"
REF = DEVICE / "out/bootprogress-lsw-exact-20261201-c"
REF_BOOT = "de489be86efa6e8e385a07d33c1ea8198efd6e40f492651058fba0051d69936e"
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
  if (first) enuma_ds_set (3u << DS_WRITE, (ok ? DS_OK : DS_FAIL) << DS_WRITE);
  return ok;
""")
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
               '#include "PersistOverlay.h"\n#include "store-report.h"\n')
    text = one(text, "    // A big seed (SeedDisk.h)",
               "    enuma_ds_begin(mode);\n    // A big seed (SeedDisk.h)")
    text = one(text, "    if (isBig && mode == 1) {\n",
               "    if (!mode) enuma_ds_reason(DS_OFF);\n"
               "    if (isBig && mode == 1) {\n"
               "      enuma_ds_reason(DS_UNSUPPORTED);\n")
    text = one(text, "        native_data_persist_header = static_cast<uint32_t>(overlay.header);\n",
               """        native_data_persist_header = static_cast<uint32_t>(overlay.header);
        if (result == persist::Open::Fresh) enuma_ds_overlay(DS_RESET, DS_CLEAR);
        else if (result == persist::Open::Resumed) enuma_ds_overlay(DS_RESUMED, DS_CLEAR);
        else if (result == persist::Open::Failed) enuma_ds_overlay(DS_BAD, DS_IO);
        else if (overlay.header == 2) enuma_ds_overlay(DS_BAD, DS_HEADER);
        else if (result == persist::Open::Kept) enuma_ds_overlay(DS_KEPT, DS_CLEAR);
        else enuma_ds_overlay(DS_NONE, DS_CLEAR);
""")
    return text


class Overlay:
    def __init__(self, live, transforms):
        self.live = live
        self.transforms = transforms
        self.out = live.OUT
        self.r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))

    def config(self, data):
        return self.transforms.stage_args(data, True)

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
        text = live.one(banner.read_text(), '#include "live-raster.h"\n',
                        '#include "live-raster.h"\n#define ENUMA_DS_RENDER 1\n#include "store-report.h"\n')
        text = live.one(text, "\tpanel_bb_reports(page);\n",
                        "\tpanel_bb_reports(page);\n"
                        "\tenuma_ds_row(page->main[43].text, PANEL_COLS);\n"
                        "\tpage->main[43].fg = PANEL_WHITE;\n")
        text = live.one(text, "\tenuma_live_log_lines();\n",
                        "\tenuma_live_log_lines();\n"
                        "\tenuma_ds_row(enuma_live_rows[10], LIVE_COLS);\n")
        banner.write_text(text)
        raster = out / "live-raster.h"
        raster.write_text(live.one(raster.read_text(), "LIVE_DIAG_ROWS = 10", "LIVE_DIAG_ROWS = 11"))
        test = out / "test-store-report"
        host_env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
        base.run("compile-test-store-report", ["/usr/bin/cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", "-fno-pie", "-no-pie", HERE / "test-report.c", "-o", test], env=host_env)
        base.run("test-store-report", [test], env=host_env)
        return FLAGS, ((UFS / archive.name, archive), (RAM, ram_archive))


def build_live(out, enabled, first, transforms):
    spec = importlib.util.spec_from_file_location("live_banner_baseline", LIVE / "build.py")
    live = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(live)
    live.need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    live.need(first is None or enabled, "pass2 requires --enable and a fresh output")
    live.OUT, live.PASS2 = out, False
    out.mkdir()
    (out / "tmp").mkdir()
    live.EXTRACT = Path(tempfile.mkdtemp(prefix="extract-", dir=out / "tmp"))
    overlay = Overlay(live, transforms)
    result = live.build(overlay if enabled else None)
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
        names += ["NativeRamBlock.o", "libRamBlock.a"]
    result = dict(enabled=enabled, manifest=result, hashes={name: live.sha(out / name) for name in names})
    if first:
        live.need(result == load(first / "result.json"), "pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
