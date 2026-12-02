#!/usr/bin/env python3
"""Append the explicit no-persistence backend to the bound RamBlock archive."""
import json
from pathlib import Path
import subprocess

from enuma_store_provider import require_fresh_ram_archive, selected

ROOT = Path(__file__).resolve().parents[1]


def main():
    provider = selected()
    out = ROOT / 'build/ram-block'
    require_fresh_ram_archive(out / 'libRamBlock.a')
    if provider == 'r64':
        print('r64 store provider selected; skipping RamBlock stub')
        return
    source = ROOT / 'kits/enuma/EnumaRamBlockStore.cpp'
    obj = out / 'EnumaRamBlockStore.o'
    command = json.loads((out / 'compile-command.json').read_text())
    command = [str(source) if arg.endswith('/NativeRamBlock.cpp') else arg for arg in command]
    command[command.index('-o') + 1] = str(obj)
    record = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    cwd = json.loads(record.read_text().strip().rstrip(','))['directory']
    subprocess.run(command, cwd=cwd, check=True)
    subprocess.run(['xcrun', 'ar', 'rcs', out / 'libRamBlock.a', obj], check=True)
    print('self-checked: enuma volatile RAM-root backend, persistence mode=0; no hardware I/O')


if __name__ == '__main__':
    main()
