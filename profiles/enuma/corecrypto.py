#!/usr/bin/env python3
"""Build the corecrypto archive (with ARMv8 HW SHA-256) against this graph's XNU objects."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE.parent / "external/enuma-full-ext/corecrypto"
REVISION = "11fba65b12d8830630e248dfa8344caf8b065f26"
OBJROOT = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837")
SCRIPTS = ("build-corecrypto-14.py", "pbxproj.py", "kernel_target.py", "xnu_symbols.py")
REQUIRED_FLAGS = (
    "-mkernel", "-ffreestanding", "-fno-builtin", "-fno-stack-check",
    "-std=gnu99", "-fblocks", "-O2", "-fno-vectorize", "-fno-slp-vectorize",
    "-mno-implicit-float", "-DKERNEL=1", "-DKERNEL_PRIVATE=1", "-DBUILDKERNEL=1",
    "-DCC_USE_ASM=0", "-DNDEBUG=1", "-DCC_DISABLE_RSAKEYGEN=1",
)
# ARMv8 hardware SHA-256 gate:
# - Only SHA-256/224 dispatch C files switch -DCC_USE_ASM=0 -> -DCC_USE_ASM=1 + -march=armv8-a+crypto
#   while strictly preserving -mno-implicit-float, -fno-vectorize, -fno-slp-vectorize.
# - Both arm64 SHA-256 assembly sources are compiled with -x assembler-with-cpp, -DBUILDKERNEL=1
#   (saves/restores v0-v7, v16-v24 around EL1 execution), -march=armv8-a+crypto, and
#   -D__apple_build_version__=15000000 (selects modern LLVM v0.4s crypto syntax in arm64_isa_compatibility.h).
SHA256_HW_C_SOURCES = (
    "ccsha2/src/ccsha256_di.c",
    "ccsha2/src/ccsha256_vng_arm_di.c",
    "ccsha2/src/ccsha224_di.c",
    "ccsha2/src/ccsha224_vng_arm_di.c",
)
SHA256_HW_ASM_SOURCES = (
    "acceleratecrypto/Source/sha256/arm64/sha256_compress_arm64.s",
    "acceleratecrypto/Source/sha256/arm64/sha256_compress_arm64neon.s",
)
SHA256_HW_REQUIRED_SYMBOLS = (
    "_AccelerateCrypto_SHA256_compress",
    "_AccelerateCrypto_SHA256_compress_arm64neon",
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage_xnu(tree, paths, merge):
    lines, _ = merge.xnu_inputs(*paths)
    root = tree / OBJROOT
    root.mkdir(parents=True)
    objects = tree / "xnu-inputs"
    objects.mkdir()
    with tarfile.open(paths[0], "r:") as archive:
        for name in (*lines, "metadata/all-alias.exp"):
            member = archive.getmember(name)
            destination = objects / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            with archive.extractfile(member) as source, destination.open("wb") as target:
                shutil.copyfileobj(source, target)
    (root / "link.filelist").write_text(
        "".join(str(objects / name) + "\n" for name in lines))
    shutil.copyfile(objects / "metadata/all-alias.exp", root / "all-alias.exp")


def patch_build_script(text):
    """Enable ARMv8 HW SHA-256 in the staged copy of build-corecrypto-14.py."""
    def replace_once(src, old, new):
        if src.count(old) != 1:
            raise ValueError(f"build-corecrypto-14.py anchor differs: {old[:72]}")
        return src.replace(old, new, 1)

    text = replace_once(
        text,
        "sources = [resolve(objects[key]['fileRef']) for key in phase['files']\n"
        "           if objects[objects[key]['fileRef']].get('path', '').endswith('.c')]\n",
        "sources = [resolve(objects[key]['fileRef']) for key in phase['files']\n"
        "           if objects[objects[key]['fileRef']].get('path', '').endswith('.c')]\n"
        f"SHA256_HW_C_SOURCES = {SHA256_HW_C_SOURCES!r}\n"
        f"SHA256_HW_ASM_SOURCES = {SHA256_HW_ASM_SOURCES!r}\n"
        "sources.extend(SOURCE / rel for rel in SHA256_HW_ASM_SOURCES)\n",
    )
    text = replace_once(
        text,
        "def compile_one(source):\n"
        "    relative = str(source.relative_to(SOURCE))\n"
        "    name = hashlib.sha256(relative.encode()).hexdigest()[:12] + '-' + source.stem\n"
        "    destination = object_dir / (name + '.o')\n"
        "    result = subprocess.run([*command, '-c', source, '-o', destination], stdout=subprocess.PIPE,\n"
        "                            stderr=subprocess.STDOUT, text=True)\n",
        "def compile_one(source):\n"
        "    relative = source.relative_to(SOURCE).as_posix()\n"
        "    name = hashlib.sha256(relative.encode()).hexdigest()[:12] + '-' + source.stem\n"
        "    destination = object_dir / (name + '.o')\n"
        "    if relative in SHA256_HW_ASM_SOURCES:\n"
        "        cmd = []\n"
        "        skip_next = False\n"
        "        for tok in command:\n"
        "            if skip_next:\n"
        "                skip_next = False\n"
        "                continue\n"
        "            if tok == '-include':\n"
        "                skip_next = True\n"
        "                continue\n"
        "            if tok in ('-std=gnu99', '-fblocks', '-DCC_USE_ASM=0'):\n"
        "                continue\n"
        "            cmd.append(tok)\n"
        "        cmd.extend(['-march=armv8-a+crypto', '-D__apple_build_version__=15000000', '-x', 'assembler-with-cpp'])\n"
        "        if '-include' in command:\n"
        "            cmd.append('-D_AccelerateCrypto_SHA256_compress=_cc14_AccelerateCrypto_SHA256_compress')\n"
        "    elif relative in SHA256_HW_C_SOURCES:\n"
        "        cmd = [('-DCC_USE_ASM=1' if tok == '-DCC_USE_ASM=0' else tok) for tok in command]\n"
        "        cmd.append('-march=armv8-a+crypto')\n"
        "    else:\n"
        "        cmd = list(command)\n"
        "    result = subprocess.run([*cmd, '-c', source, '-o', destination], stdout=subprocess.PIPE,\n"
        "                            stderr=subprocess.STDOUT, text=True)\n",
    )
    text = replace_once(
        text,
        "          'module_version': '14.0', 'target': TRIPLE, 'assembly_enabled': False,\n",
        "          'module_version': '14.0', 'target': TRIPLE, 'assembly_enabled': True, 'sha256_hw_asm': True,\n",
    )
    text = replace_once(
        text,
        "defined = names(archive, '-U')\n",
        "defined = names(archive, '-U')\n"
        "req_hw = (('_cc14_AccelerateCrypto_SHA256_compress', '_AccelerateCrypto_SHA256_compress_arm64neon')\n"
        "          if '-include' in command else "
        f"{SHA256_HW_REQUIRED_SYMBOLS!r})\n"
        "missing_hw = [s for s in req_hw if s not in defined]\n"
        "if missing_hw:\n"
        "    raise SystemExit(f'Missing ARMv8 HW SHA-256 symbols in archive: {missing_hw}')\n",
    )
    return text


def validate_variant(directory, variant, sha256):
    suffix = "-namespaced" if variant else ""
    report = json.loads((directory / f"build-report{suffix}.json").read_text())
    survey = json.loads((directory / f"link-survey{suffix}.json").read_text())
    command = json.loads((directory / f"compile-command{suffix}.json").read_text())
    archive = directory / f"libcorecrypto_kernel_noasm{suffix}.a"
    if (report["source_revision"] != REVISION or report["target"] != "arm64-apple-ios17.0"
            or report["assembly_enabled"] is not True or report.get("sha256_hw_asm") is not True
            or report["failures"] != 0
            or report["compiled_sources"] < 1
            or report["object_architecture_and_deployment_audited"] != report["compiled_sources"]
            or report["namespace_isolated"] is not variant
            or report["archive_sha256"] != sha256(archive)):
        raise ValueError(f"invalid corecrypto {suffix or 'plain'} build report")
    if (not all(command.count(flag) == 1 for flag in REQUIRED_FLAGS)
            or command[command.index("-target") + 1] != "arm64-apple-ios17.0"
            or ("-include" in command) is not variant):
        raise ValueError(f"invalid corecrypto {suffix or 'plain'} compile flags")
    compiled = {obj["source"]: obj.get("exit_code") for obj in report.get("objects", [])}
    if any(compiled.get(rel) != 0 for rel in SHA256_HW_ASM_SOURCES):
        raise ValueError(f"corecrypto {suffix or 'plain'} missing compiled ARMv8 SHA-256 assembly objects")
    unresolved = set(survey.get("missing_kernel_names", ())) | set(survey.get("unresolved_external_names", ()))
    if any(sym in unresolved for sym in SHA256_HW_REQUIRED_SYMBOLS):
        raise ValueError(f"corecrypto {suffix or 'plain'} has unresolved ARMv8 SHA-256 symbols")
    if variant and survey["duplicate_kernel_names"]:
        raise ValueError("namespaced corecrypto still collides with generated XNU symbols")
    return report


def build(sdk, sdk_manifest, xnu_paths, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    xnu = load("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
    arm = load("enuma_arm_drivers", DEVICE / "profiles/enuma/arm-drivers.py")
    cc = load("enuma_cc_kext", DEVICE / "profiles/enuma/cc-kext.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    merge = load("enuma_merge_filelist", DEVICE / "profiles/enuma/merge-filelist.py")
    sdk_record = cc.validate_sdk(sdk, sdk_manifest, xnu.sha256)
    tree = work / "tree"
    cache = tree / ".cache"
    cache.mkdir(parents=True)
    with tarfile.open(sdk, "r:") as archive:
        archive.extractall(cache, filter="data")
    stage_xnu(tree, xnu_paths, merge)
    scripts = tree / "scripts"
    scripts.mkdir()
    for name in SCRIPTS:
        shutil.copyfile(BASE / "scripts" / name, scripts / name)
    build_script = scripts / SCRIPTS[0]
    build_script.write_text(patch_build_script(build_script.read_text()))
    env = arm.environment(tree, xnu.build_environment(work))
    env["CCC_OVERRIDE_OPTIONS"] += (f" +-ffile-prefix-map={work}=/__enuma_build__"
                                    " +-fdebug-compilation-dir=/__enuma_build__")
    env.update(GIT_OPTIONAL_LOCKS="0", GIT_NO_LAZY_FETCH="1")
    for path in (SOURCE,):
        actual = subprocess.check_output(["/usr/bin/git", "-C", str(path), "rev-parse", "HEAD"],
                                         env=env, text=True).strip()
        status = subprocess.check_output(
            ["/usr/bin/git", "-C", str(path), "status", "--porcelain", "--ignored",
             "--untracked-files=all"], env=env, text=True)
        if actual != REVISION or status:
            raise ValueError(f"corecrypto source is not a clean checkout of {REVISION}: {path}")
    staged = tree / "refer/corecrypto-2023"
    staged.parent.mkdir()
    shutil.copytree(SOURCE, staged, symlinks=True)
    commands = []
    for variant in (False, True):
        label = "namespaced" if variant else "plain"
        argv = [sys.executable, "-B", str(scripts / SCRIPTS[0])]
        if variant:
            argv.append("--namespace")
        result = subprocess.run(argv, cwd=tree, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        log = work / (label + ".log")
        log.write_text(result.stdout)
        commands.append({"argv": argv, "cwd": str(tree), "exit": result.returncode})
        if result.returncode:
            raise ValueError(f"corecrypto {label}: {direct.first_error(result.stdout, result.returncode)}; log: {log}")
        validate_variant(tree / "build/corecrypto-2023", variant, xnu.sha256)
    built = tree / "build/corecrypto-2023"
    names = ("libcorecrypto_kernel_noasm.a", "libcorecrypto_kernel_noasm-namespaced.a",
             "namespace.h")
    files = []
    for name in names:
        destination = output / name
        shutil.copyfile(built / name, destination)
        files.append({"name": name, "sha256": xnu.sha256(destination)})
    report = {
        "scope": "corecrypto-kernel-armv8-sha256", "link_closure_complete": False,
        "recipe": "UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241 scripts/build-corecrypto-14.py + enuma ARMv8 HW SHA-256 (.s + BUILDKERNEL=1 + +crypto), BSD-2-Clause-Patent",
        "sha256_hw_asm": True,
        "sha256_hw_c_sources": list(SHA256_HW_C_SOURCES),
        "sha256_hw_asm_sources": list(SHA256_HW_ASM_SOURCES),
        "source": {"repository": "ONLYA/corecrypto-2023", "revision": REVISION,
                   "license": "original per-file notices", "provenance": "third-party snapshot; not authenticated against an Apple archive"},
        "sdk_sha256": sdk_record["sdk_sha256"], "xnu_objects_sha256": xnu.sha256(xnu_paths[0]),
        "files": files, "commands": commands, "runtime_qualified": False,
    }
    (output / "corecrypto.json").write_text(direct.logical_manifest(report, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, nargs=2, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(*(p.resolve() for p in args.sdk), [p.resolve() for p in args.xnu],
          args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
