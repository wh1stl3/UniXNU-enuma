#!/usr/bin/env python3
"""Build the board dispatcher into the verified Virtio storage archive."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from types import SimpleNamespace


DEVICE = Path(__file__).resolve().parents[1]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
sys.path.insert(0, str(BASE / "scripts"))
from kernel_target import check_object
from unixnu.kernel import linux_env


NAMES = ("root_authorized", "volume_device", "manifest_sha384")


def run(args, cwd):
    subprocess.run(list(map(str, args)), cwd=cwd, check=True)


def copy_storage_aliases(tree):
    for directory, canonical, native in (
        (tree / "build/virtio-mmio-block", "VirtioMmioBlock.o", "NativeVirtioBlock.o"),
        (tree / "build/ram-block", "RamBlock.o", "NativeRamBlock.o"),
    ):
        shutil.copyfile(directory / native, directory / canonical)


def main():
    tree = Path.cwd()
    device = Path(os.environ["UNIXNU_DEVICE"]).resolve()
    expected = linux_env(SimpleNamespace(tree=tree))["CCC_OVERRIDE_OPTIONS"]
    if os.environ.get("CCC_OVERRIDE_OPTIONS") != expected:
        raise ValueError("verified-block compilation requires the unchanged official Linux compiler environment")
    out = tree / "build/virtio-mmio-block"
    base = json.loads((out / "compile-command.json").read_text())
    record = json.loads((tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/"
                         "IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
    source = [i for i, arg in enumerate(base) if arg.endswith("/NativeVirtioBlock.cpp")]
    if len(source) != 1 or base.count("-o") != 1:
        raise ValueError("unexpected Virtio compile record")
    files = [
        ("EnumaVirtioBlockWrapper.cpp", "NativeVirtioBlock.o",
         ["-I", str(tree / "drivers/VirtioMmioBlock"),
          "-I", str(tree / "kits/VerifiedRoot/include"),
          "-DNATIVE_VERIFIED_BLOCK=1", "-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1"]),
        ("EnumaUfsOwnerQuery.cpp", "EnumaUfsOwnerQuery.o",
         ["-Dnative_verified_block_" + name + "=enuma_ufs_verified_block_" + name for name in NAMES] +
         ["-Dnative_ufs_block_authenticates=enuma_ufs_provider_filter",
          "-DENUMA_SHARED_VERIFIED_BLOCK_DIAGNOSTICS=1"]),
        ("EnumaVerifiedBlockDispatch.cpp", "EnumaVerifiedBlockDispatch.o", []),
    ]
    commands = []
    for source_name, object_name, extra in files:
        command = base.copy()
        command[source[0]] = str(device / "package" / source_name)
        command[command.index("-o") + 1] = str(out / object_name)
        command.extend(extra)
        run(command, record["directory"])
        check_object((out / object_name).read_bytes(), object_name)
        commands.append(command)
    run([sys.executable, tree / "scripts/build-virtio-mmio-bindings.py",
         "--component", "VirtioMmioBlock", "--directory", out], tree)
    archive = out / "libVirtioMmioBlock.a"
    run(["llvm-ar", "rcsD", archive, out / "EnumaUfsOwnerQuery.o",
         out / "EnumaVerifiedBlockDispatch.o"], tree)
    text = subprocess.check_output(["llvm-nm", "-A", "-m", "-g", "--defined-only", str(archive)],
                                   cwd=tree, text=True)
    for name in NAMES:
        symbol = "_native_verified_block_" + name
        lines = [line for line in text.splitlines() if line.split() and line.split()[-1] == symbol]
        if len(lines) != 1 or "EnumaVerifiedBlockDispatch.o:" not in lines[0] or "weak external" in lines[0]:
            raise ValueError(f"nonunique or non-strong dispatcher symbol {symbol}: {lines}")
    copy_storage_aliases(tree)
    result = {"commands": commands, "compiler_override": expected,
              "archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
              "validation": "self-checked object/archive symbols; final link and runtime unverified"}
    (out / "enuma-dispatch-build.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"self-checked verified-block dispatch archive: {result['archive_sha256']}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"verified-block dispatch build stopped: {exc}")
