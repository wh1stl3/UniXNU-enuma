#!/usr/bin/env python3
"""Build the enabled Data-store RamBlock archive from the core pre-state."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
CORE_RAMBLOCK = "d5c3254d6837d4b8d90fe315a7b6932c77e9d12fda2ed039af44f29a3120d849"
CORE_RAMBLOCK_ARCHIVE = "447a0a6b32c0e542615778478bfab25f3fca07958fb5a87ba7014b032eaaba4a"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch_persist_overlay(text, replace_once):
    text = replace_once(
        text,
        "    if (header == 0) {\n"
        "      for (uint64_t b = 0; b < bb; ++b) if (!ops.read (1 + b, 1, bitmap + b * kBlock)) return Open::Failed;\n"
        "      // Bits past the last page must be clear, or the loader would read blocks outside the window.\n"
        "      for (uint64_t i = pages; i < bb * 8ULL * kBlock; ++i) if (has (i)) return Open::Failed;\n"
        "      for (uint64_t i = 0; i < pages; ++i) present += has (i);\n"
        "      active = true;\n"
        "      return Open::Resumed;\n"
        "    }\n",
        "    if (header == 0) {\n"
        "      constexpr uint64_t kBitmapBatch = 128;\n"
        "      for (uint64_t b = 0; b < bb;) {\n"
        "        uint32_t n = uint32_t (bb - b < kBitmapBatch ? bb - b : kBitmapBatch);\n"
        "        if (!ops.read (1 + b, n, bitmap + b * kBlock)) return Open::Failed;\n"
        "        b += n;\n"
        "      }\n"
        "      // Bits past the last page must be clear, or the loader would read blocks outside the window.\n"
        "      for (uint64_t i = pages; i < bb * 8ULL * kBlock; ++i) if (has (i)) return Open::Failed;\n"
        "      const uint64_t words = (bb * kBlock) / sizeof (uint64_t);\n"
        "      for (uint64_t w = 0; w < words; ++w) {\n"
        "        uint64_t v = 0;\n"
        "        memcpy (&v, bitmap + w * sizeof (uint64_t), sizeof (uint64_t));\n"
        "        present += uint64_t (__builtin_popcountll (v));\n"
        "      }\n"
        "      active = true;\n"
        "      return Open::Resumed;\n"
        "    }\n",
    )
    return text


def build(headers, output):
    core = load_core()
    output.mkdir()
    base = output / "base"
    bindings = output / "bindings"
    core.ramblock(headers, base, expect_sha256=CORE_RAMBLOCK)
    core.bindings(headers, base / "NativeRamBlock.o", bindings,
                  expect_native_sha256=CORE_RAMBLOCK,
                  expect_archive_sha256=CORE_RAMBLOCK_ARCHIVE)
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    source = base / "source/NativeRamBlock.cpp"
    source.write_text(live["stage_ram"](source.read_text(), candidate["replace_once"]))
    overlay_hdr = base / "source/PersistOverlay.h"
    overlay_hdr.write_text(patch_persist_overlay(overlay_hdr.read_text(), candidate["replace_once"]))
    lines = (base / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    obj = output / "NativeRamBlock.o"
    command = shlex.split(lines[1])
    command[command.index("-o") + 1] = str(obj)
    command[command.index("-MF") + 1] = str(obj.with_suffix(".d"))
    command.extend(("-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE)))
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(command, cwd=directory[1], env=env)
    shutil.copyfile(bindings / "original-bindings.o", output / "original-bindings.o")
    archive = output / "libRamBlock.a"
    shutil.copyfile(bindings / archive.name, archive)
    core.run([core.AR, "rD", archive, obj], env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
