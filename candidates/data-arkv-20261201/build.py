#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Replay the no-reset Data store build with an optional read-only ARKV probe."""
import argparse
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import sys
import tomllib
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / "out/enuma-data-store-first-install-20261201-on1"
BASE_BOOT = "f29fa49c65f112c549c97c00272dfa87e0261a72d1d4cdb476fef05d387009ac"
EXEC = ROOT / "out/keystore-panel-20261127-r1"
PINS = {
    "libShengUfs.a": "928bda98c27fd7bd409ac697f5178af09b5c0f56a1e0372aac8008b7f1dc045e",
    "libRamBlock.a": "c57aee61c85e742ae13e05ecdc0ead2cb83c2f76022a6e6f816cdb834933e85e",
    "libEnumaGopLegacy.a": "48f3c5024677d48ddd1ff1eb8627971056044e115cb506acdefd805d47109954",
    "sys_ulock.o": "4cee8fa7bd95d944d3c933fd695e9285383138e6c85ce20131b1da50d1fa8543",
}
HIST = runpy.run_path(str(ROOT / "candidates/data-ark-20261201/build.py"))
run, sha = HIST["run"], HIST["sha"]
CORE, EPOCH, MEMBERS = (HIST[k] for k in ("CORE", "EPOCH", "MEMBERS"))


def need(condition, message):
    if not condition:
        raise SystemExit(message)


def one(text, before, after):
    need(text.count(before) == 1, f"non-unique seam: {before.strip()}")
    return text.replace(before, after)


def record(path):
    return json.loads((path / "commands.json").read_text())


def build(out, enabled):
    need(out.parent == ROOT / "out" and not out.exists(), "fresh device out/ child required")
    cc = record(EXEC)["compile-kern_exec.o"]
    commands = record(BASE)
    sys.path.insert(0, str(CORE / "scripts"))
    from unixnu.kernel import linux_env
    env = {**os.environ, **linux_env(SimpleNamespace(tree=Path(cc["cwd"]).parents[3])),
           "PYTHONDONTWRITEBYTECODE": "1", "MTOOLS_SKIP_CHECK": "1", "TZ": "UTC"}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    need(run(["git", "-C", CORE, "rev-parse", "HEAD"], ROOT, env).strip() == HIST["PIN"],
         "UniXNU pin changed")
    need(sha(BASE / "boot.img") == BASE_BOOT, "no-reset boot pin changed")
    out.mkdir()

    def replay(command, args):
        return run(args, command["cwd"], env)

    for name, digest in PINS.items():
        need(sha(BASE / name) == digest, f"{name} input pin changed")
        shutil.copyfile(BASE / name, out / name)
        os.utime(out / name, (EPOCH, EPOCH))

    package = ROOT / "package"
    filelist = (BASE / "link.filelist").read_text().replace(str(BASE) + "/", str(out) + "/")
    video = out / "video_console.o"
    if enabled:
        for pattern in ("*.h", "*.inc", "video_console.c"):
            for path in BASE.glob(pattern):
                shutil.copyfile(path, out / path.name)
        banner = out / "live-banner.inc"
        text = banner.read_text()
        for before, after in (
            ('#include "store-report.h"\n', '#include "store-report.h"\n#include "EnumaDataArkvPanel.h"\n'),
            ("\tpage->main[43].fg = PANEL_WHITE;\n",
             "\tpage->main[43].fg = PANEL_WHITE;\n"
             "\tenuma_arkv_row(page->main[44].text, PANEL_COLS);\n\tpage->main[44].fg = PANEL_WHITE;\n"),
            ("\tenuma_ds_row(enuma_live_rows[10], LIVE_COLS);\n",
             "\tenuma_ds_row(enuma_live_rows[10], LIVE_COLS);\n"
             "\tenuma_arkv_row(enuma_live_rows[11], LIVE_COLS);\n"),
        ):
            text = one(text, before, after)
        banner.write_text(text)
        raster = out / "live-raster.h"
        raster.write_text(one(raster.read_text(), "LIVE_DIAG_ROWS = 11", "LIVE_DIAG_ROWS = 12"))
        vc = commands["compile-video_console.o"]
        replay(vc, [a.replace(str(BASE), str(out)) for a in vc["argv"]] +
               ["-I", package])

        src = out / "src/bsd/kern"
        src.mkdir(parents=True)
        shutil.copyfile(EXEC / "kern_exec.c", src / "kern_exec.c")
        for pattern in ("*.h", "*.inc"):
            for path in EXEC.glob(pattern):
                shutil.copyfile(path, src / path.name)
        run(["patch", "--fuzz=0", "-p1", "-i", ROOT / "patches/xnu/enuma-data-ark.patch"], out / "src", env)
        for source, obj in ((src / "kern_exec.c", "kern_exec.o"),
                            (package / "EnumaDataArkv.c", "EnumaDataArkv.o"),
                            (package / "EnumaDataArkMetadata.c", "EnumaDataArkMetadata.o")):
            args = cc["argv"][:]
            args[2], args[4] = source, out / obj
            args += ["-iquote", EXEC, "-I", package, f"-ffile-prefix-map={out}=.",
                     "-DXNU_ENUMA_DATA_ARK=1"]
            if obj != "kern_exec.o":
                args.append("-mgeneral-regs-only")
            replay(cc, args)
            os.utime(out / obj, (EPOCH, EPOCH))
        filelist = one(filelist, f"{EXEC / 'kern_exec.o'}\n",
                       "".join(f"{out / obj}\n" for obj in
                               ("kern_exec.o", "EnumaDataArkv.o", "EnumaDataArkMetadata.o")))
        imports = run(["llvm-nm", "-u", out / "EnumaDataArkv.o"], out, env)
        need(all(symbol in imports.split() for symbol in
                 ("_vn_rdwr", "_VNOP_READDIR", "_vfs_getattr", "_kernel_thread_start")),
             "missing read/worker interface")
        forbidden = {"_vn_open_auth", "_VNOP_WRITE", "_vn_create", "_vn_rename",
                     "_vn_remove", "_vnode_setattr", "_VNOP_SETATTR", "_VNOP_FSYNC"}
        need(not forbidden.intersection(imports.split()), "unexpected write interface")
    else:
        shutil.copyfile(BASE / video.name, video)
    os.utime(video, (EPOCH, EPOCH))
    (out / "link.filelist").write_text(filelist)

    for tag in ("link", "prelink"):
        command = commands[tag]
        replay(command, [a.replace(str(BASE) + "/", str(out) + "/") for a in command["argv"]])
    for name in ("native.macho", "prelink.macho"):
        need(not run(["llvm-nm", "-u", out / name], out, env).strip(), f"{name}: undefined symbols")
        need(os.fsencode(out) not in (out / name).read_bytes(), f"{name}: output path leaked")
    assembly = run(["llvm-objdump", "-d", "--disassemble-symbols=_load_init_program",
                    out / "native.macho"], out, env)
    need(len(re.findall(r"\bbl\s+[^\n]*<_enuma_data_ark>", assembly)) == int(enabled),
         "unexpected DataArk hook call count")
    need((b"ARKV pending\0" in (out / "prelink.macho").read_bytes()) == enabled,
         "unexpected ARKV renderer presence")

    data = (BASE / "boot.img").read_bytes()
    need(data[:8] == b"ANDROID!", "invalid no-reset boot header")
    kernel_size, ramdisk_size = (struct.unpack_from("<I", data, i)[0] for i in (8, 16))
    page = struct.unpack_from("<I", data, 36)[0]
    start = page * (1 + (kernel_size + page - 1) // page)
    (out / "boot-kernel.bin").write_bytes(data[page:page + kernel_size])
    payload = out / "payload.img"
    payload.write_bytes(data[start:start + ramdisk_size])

    def members(tag):
        hashes = {}
        for name in MEMBERS:
            dest = out / f"{tag}-{name.replace('/', '_')}"
            run(["mcopy", "-i", payload, "::/EFI/UniXNU/" + name, dest], out, env)
            hashes[name] = sha(dest)
        return hashes

    before = members("before")
    staged = out / "staged-kernel.macho"
    shutil.copyfile(out / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    if enabled:
        run(["mcopy", "-o", "-m", "-i", payload, staged, HIST["MEMBER"]], out, env)
    after = members("after")
    need(after == {**before, "Payloads/kernel.macho": sha(staged)},
         "payload member mismatch")
    entry, = (e for e in tomllib.loads((out / "after-unixnu.toml").read_text())["entry"]
              if e["id"] == "xnu")
    store = [a for a in entry["args"].split() if a.startswith(("sheng-data-persist=", "sheng-data-reset="))]
    need(store == ["sheng-data-persist=2"], "not the no-reset Data store configuration")
    command = commands["bootimg"]
    replay(command, [sys.executable if i == 0 else a.replace(str(BASE) + "/", str(out) + "/")
                     for i, a in enumerate(command["argv"])])
    final = (out / "boot.img").read_bytes()
    need(len(final) == len(data) and final[page:start] == data[page:start] and
         final[start:start + ramdisk_size] == payload.read_bytes(), "boot image readback mismatch")
    boot = sha(out / "boot.img")
    need((boot == BASE_BOOT) != enabled, "unexpected default/opt-in boot identity")
    result = {"enabled": enabled, "boot_sha256": boot, "kernel_sha256": sha(staged),
              "members": after, "store_args": store}
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--enable", action="store_true")
    args = parser.parse_args()
    build(args.out.resolve(), args.enable)
