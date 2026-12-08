#!/usr/bin/env python3
"""Connect the profile's cached kernel and payload to UniXNU's packagers."""

import argparse
import os
from pathlib import Path
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
UEFI = DEVICE.parent / "uefi-enuma"
TRUST = DEVICE / "out/enuma-declared-apple-inputs-20261208/original-static-system.bundle"
SEED = DEVICE / "out/enuma-declared-apple-inputs-20261208/data.dbr"
FD = UEFI / "Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
DTB = DEVICE / ".cache/firmware/dtb/sm8250-xiaomi-enuma.dtb"
BOARD = DEVICE / "configs/enuma_ufs_boot.toml"
LOCAL = BASE / "unixnu.local.toml"

sys.path.insert(0, str(BASE / "scripts"))
from unixnu import bootimg, payload
from unixnu.cli import parser as unixnu_parser
from unixnu.config import Context


def prepare_context(out, step, inputs):
    out = out.resolve()
    if not out.is_relative_to((DEVICE / "out").resolve()):
        raise ValueError("packaging output must remain under the device out directory")
    overlay = out / "device"
    overlay.mkdir()
    (overlay / "board.toml").symlink_to(BOARD)
    for name in ("configs", "dts", "feeds.toml", "unixnu.lock"):
        (overlay / name).symlink_to(DEVICE / name, target_is_directory=(DEVICE / name).is_dir())
    home, tmp = out / "home", out / "tmp"
    home.mkdir()
    tmp.mkdir()
    os.environ.clear()
    os.environ.update({"HOME": str(home), "TMPDIR": str(tmp), "PATH": "/usr/bin:/bin",
                       "LC_ALL": "C", "TZ": "UTC", "PYTHONDONTWRITEBYTECODE": "1"})
    common = ["-D", str(overlay), "--out", str(out / "unixnu"), "--config", str(LOCAL),
              "--local-module", f"soc:sm8250={SOC}"]
    if step == "payload":
        argv = ["payload", *common, "--kernel", str(inputs[1]), "--trust-cache", str(TRUST),
                "--data-ramdisk", str(SEED)]
    else:
        argv = ["bootimg", *common, "--uefi", str(UEFI), "--fd", str(FD), "--dtb", str(DTB),
                "--ramdisk", str(inputs[0]), "-o", str(out / "boot.img")]
    ctx = Context(unixnu_parser().parse_args(argv))
    ctx.refuse_example()
    if (ctx.profile_roots["os"] != BASE / "profiles/os/ipados-17.7.11-21H461"
            or ctx.profile_roots["arch"] != BASE / "profiles/arch/arm64"):
        raise ValueError("packaging profile requires ipados-17.7.11-21H461 on arm64")
    return ctx


def build(step, out, inputs):
    ctx = prepare_context(out, step, inputs)
    if step == "payload":
        extra = list(ctx.args.kernel_arg or [])
        names = {item.split("=", 1)[0] for item in extra}
        arguments = [item for item in ctx.board["payload"]["kernel_args"]
                     if item.split("=", 1)[0] not in names] + extra
        payload.check_native_root(inputs[1], arguments)
        payload.build(ctx, inputs[1])
        shutil.copyfile(payload.paths(ctx)[1], out / "payload.img")
    else:
        bootimg.build(ctx, UEFI, FD, DTB, inputs[0], out / "boot.img")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=("payload", "bootimg"))
    parser.add_argument("out", type=Path)
    parser.add_argument("inputs", nargs="+", type=Path)
    args = parser.parse_args()
    if len(args.inputs) != (2 if args.step == "payload" else 1):
        parser.error("payload expects both definition outputs; bootimg expects the payload")
    build(args.step, args.out.resolve(), args.inputs)


if __name__ == "__main__":
    main()
