# SPDX-License-Identifier: BSD-2-Clause-Patent
import os
from pathlib import Path
import re

PACKAGE = Path(__file__).resolve().parents[2] / "package"
OBJECTS = ("EnumaDataArkv.o", "EnumaDataArkMetadata.o")
VFS_WRITES = {"_vn_open_auth", "_VNOP_WRITE", "_vn_create", "_vn_rename",
              "_vn_remove", "_vnode_setattr", "_VNOP_SETATTR", "_VNOP_FSYNC"}


def compile_probe(live, base, env, command, exec_dir):
    out = live.OUT
    for obj in OBJECTS:
        src = PACKAGE / Path(obj).with_suffix(".c")
        live.replay(base, "compile-" + obj, command,
                    [(exec_dir / "kern_exec.c", src), (exec_dir / "kern_exec.o", out / obj)],
                    env, ("-mgeneral-regs-only",))
        os.utime(out / obj, (live.EPOCH, live.EPOCH))
    imports = set(base.run("arkv-imports", ["llvm-nm", "-u", out / OBJECTS[0]], env=env).split())
    live.need({"_vn_rdwr", "_VNOP_READDIR", "_vfs_getattr", "_kernel_thread_start"} <= imports,
              "missing ARKV read/worker interface")
    live.need(not VFS_WRITES & imports, "unexpected ARKV write interface")
    return tuple(out / obj for obj in OBJECTS)


def check_link(live, base, env, enabled, arkv):
    native = live.OUT / "native.macho"
    assembly = base.run("data-probe-calls", ["llvm-objdump", "-d",
                        "--disassemble-symbols=_load_init_program", native], env=env)
    live.need(len(re.findall(r"\bbl\s+[^\n]*<_enuma_data_arkv>", assembly)) == int(arkv),
              "unexpected enuma_data_arkv hook call count")
    symbols = base.run("pc-provider", ["llvm-nm", "-g", native], env=env).split()
    live.need(symbols.count("_enuma_pc_report") == int(enabled), "unexpected PC report provider")
    kernel = (live.OUT / "prelink.macho").read_bytes()
    for label, present in ((b"PC pending\0", enabled), (b"ARKV pending\0", arkv)):
        live.need((label in kernel) == present, f"unexpected {label[:-1].decode()} renderer presence")
