#!/usr/bin/env python3
"""Shared toolchain and header-unpacking helpers for enuma build nodes."""

import os
from pathlib import Path
import subprocess
import tarfile


CLANG = Path("/opt/unixnu-linux/llvm/bin/clang-24")
AR = Path("/usr/bin/llvm-ar")
BUILD_PREFIX = "/__enuma_build__"
OBJECT_CACHE_COMPILERS = {"clang", "clang-24", "clang++", "cc", "c++"}


def run(argv, **kwargs):
    command = [str(item) for item in argv]
    wrapper = os.environ.get("BK_OBJECT_CACHE_WRAPPER")
    if wrapper and command and Path(command[0]).name in OBJECT_CACHE_COMPILERS:
        command = [wrapper, *command]
    subprocess.run(command, check=True, **kwargs)


def stable_flags(work):
    return [f"-ffile-prefix-map={work.resolve()}={BUILD_PREFIX}",
            f"-fdebug-compilation-dir={BUILD_PREFIX}"]


def unpack_headers(archive, directory):
    directory.mkdir()
    with tarfile.open(archive) as source:
        source.extractall(directory, filter="data")
    ignorelist = directory / "build/ios-obj/san/kasan-blacklist-arm64"
    data = ignorelist.read_text()
    prefix = data.split("src:", 1)[1].split("/osfmk/", 1)[0] if "src:" in data and "/osfmk/" in data else None
    if prefix:
        ignorelist.write_text(data.replace(prefix, str(directory / "source")))
