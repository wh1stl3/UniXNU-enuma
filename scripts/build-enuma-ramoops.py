#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Isolated ramoops candidate based on the recorded r65 link and payload."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from types import SimpleNamespace

DEVICE = Path(__file__).resolve().parents[1]
BASE = DEVICE.parents[1] / "UniXNU"
R65 = DEVICE / "out/ufs-sm8250-fp-20261124-r65"
R64 = DEVICE / "out/ufs-sm8250-ustack-20261124-r64"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
sys.path.insert(0, str(BASE / "scripts"))
from unixnu import bootimg, payload
from unixnu.cli import parser as cli_parser
from unixnu.config import Context
from unixnu.kernel import linux_env


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--enabled", type=int, choices=(0, 1), required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    if not out.is_relative_to(DEVICE / "out") or out.exists():
        raise ValueError("output must be a fresh directory under device out")
    if subprocess.check_output(["git", "-C", BASE, "rev-parse", "HEAD"], text=True).strip() != PIN:
        raise ValueError("base HEAD changed")
    manifest = json.loads((R65 / "candidate-manifest.json").read_text())
    for name in ("native.macho", "prelink.macho", "payload.img", "boot.img"):
        if sha(R65 / name) != manifest["after"][name]:
            raise ValueError("baseline changed: " + name)
    recipe = json.loads((R65 / "commands.json").read_text())
    cc = json.loads((R64 / "commands.json").read_text())["compile-bsd_init.o"]
    src = R64 / "source/bsd/kern/bsd_init.c"
    source = src.read_text()
    anchor = "void\nbsdinit_task(void)\n{"
    if source.count(anchor) != 1:
        raise ValueError("bsdinit_task anchor changed")
    source = source.replace(anchor, '#include "EnumaRamoops.inc"\n\n' + anchor +
        "\n#if defined(XNU_ENUMA_BOOTRAMOOPS) && XNU_ENUMA_BOOTRAMOOPS\n"
        "\tenuma_ramoops_start();\n#endif", 1)
    out.mkdir()
    (out / "tmp").mkdir()
    new_src = out / "bsd_init.c"
    new_src.write_text(source)
    tree = Path(recipe["link"]["cwd"]).parents[3]
    env = {**os.environ, **linux_env(SimpleNamespace(tree=tree)),
           "TMPDIR": str(out / "tmp"), "PYTHONDONTWRITEBYTECODE": "1"}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    commands = {}

    def run(name, argv, cwd=out):
        argv = list(map(str, argv))
        p = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        (out / (name + ".log")).write_text(p.stdout)
        commands[name] = {"argv": argv, "cwd": str(cwd), "exit": p.returncode}
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        if p.returncode:
            first = next((line for line in p.stdout.splitlines() if "error:" in line.lower()),
                         p.stdout[:300])
            raise RuntimeError(f"{name}: exit {p.returncode}: {first}")

    compile_args = cc["argv"].copy()
    compile_args[compile_args.index(str(src))] = str(new_src)
    compile_args[compile_args.index("-o") + 1] = str(out / "bsd_init.o")
    compile_args += ["-I", str(DEVICE / "package"), "-iquote", str(src.parent),
                     f"-DXNU_ENUMA_BOOTRAMOOPS={args.enabled}",
                     f"-fdebug-prefix-map={out}=/enuma-ramoops",
                     f"-ffile-prefix-map={out}=/enuma-ramoops"]
    run("compile", compile_args, cc["cwd"])
    link_args = recipe["link"]["argv"].copy()
    files = Path(link_args[link_args.index("-filelist") + 1]).read_text().splitlines()
    if sum(Path(p).name == "bsd_init.o" for p in files) != 1:
        raise ValueError("expected one bsd_init.o")
    filelist = out / "link.filelist"
    filelist.write_text("".join(str(out / "bsd_init.o") + "\n" if Path(p).name == "bsd_init.o"
                                else p + "\n" for p in files))
    link_args[link_args.index("-filelist") + 1] = str(filelist)
    link_args[link_args.index("-o") + 1] = str(out / "native.macho")
    link_args.append("-Wl,-S")
    link_args = [f"-Wl,-map,{out / 'native-link.map'}" if a.startswith("-Wl,-map,") else a
                 for a in link_args]
    run("link", link_args, recipe["link"]["cwd"])
    prelink_args = recipe["prelink"]["argv"].copy()
    prelink_args[prelink_args.index("--kernel") + 1] = str(out / "native.macho")
    prelink_args[prelink_args.index("--output") + 1] = str(out / "prelink.macho")
    run("prelink", prelink_args)
    for name in ("native.macho", "prelink.macho"):
        run("undefined-" + name, ["llvm-nm", "-u", out / name])
        if (out / ("undefined-" + name + ".log")).read_text().strip():
            raise ValueError("undefined symbols in " + name)
    image = out / "payload.img"
    shutil.copyfile(R65 / "payload.img", image)
    os.utime(out / "prelink.macho", (payload.EPOCH, payload.EPOCH))
    run("replace-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
        "-i", image, out / "prelink.macho", "::/EFI/UniXNU/Payloads/kernel.macho"])
    cfg = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"
    uefi = DEVICE.parent / "uefi-enuma"
    fd = uefi / "Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    old = json.loads((R65 / "boot.json").read_text())
    if sha(fd) != old["fd_sha256"] or sha(dtb) != old["dtb_sha256"]:
        raise ValueError("firmware or DTB differs from r65")
    ctx = Context(cli_parser().parse_args(["bootimg", "-D", str(R65 / "device"),
        "--out", str(out / "work"), "--config", str(cfg),
        "--local-module", "soc:sm8250=" + str(DEVICE.parent / "UniXNU-sm8250-common")]))
    bootimg.build(ctx, uefi, fd, dtb, image, out / "boot.img")
    (out / "result.json").write_text(json.dumps({"enabled": args.enabled,
        "boot_sha256": sha(out / "boot.img"), "kernel_sha256": sha(out / "prelink.macho"),
        "device_tested": False, "panic_hook": False}, indent=2) + "\n")


if __name__ == "__main__":
    main()
