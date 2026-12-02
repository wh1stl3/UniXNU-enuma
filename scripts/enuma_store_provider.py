#!/usr/bin/env python3
import os
from pathlib import Path
import subprocess
import sys
import tomllib


def selected():
    with (Path(os.environ["UNIXNU_DEVICE"]) / "board.toml").open("rb") as stream:
        provider = tomllib.load(stream)["kernel"]["store_provider"]
    if provider not in ("stub", "r64"):
        raise ValueError(f"invalid kernel.store_provider: {provider!r}")
    return provider


def require_fresh_ram_archive(archive):
    members = subprocess.check_output(["llvm-ar", "t", str(archive)], text=True).splitlines()
    if "EnumaRamBlockStore.o" in members:
        raise ValueError(f"stale EnumaRamBlockStore.o in {archive}; rebuild the RamBlock component")


if __name__ == "__main__":
    if sys.argv[1:] == ["--check-ram"]:
        require_fresh_ram_archive(Path("build/ram-block/libRamBlock.a"))
    else:
        print(selected())
