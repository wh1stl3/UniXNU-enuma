#!/usr/bin/env python3
"""Assemble a fresh ARKV payload, ramdisk and Android boot image."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
from types import SimpleNamespace


DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
UEFI = DEVICE.parent / "uefi-enuma"
BOARD = DEVICE / "configs/enuma_ufs_boot.toml"
ADT_PROFILE = DEVICE / "profiles/enuma/adt-arkv.toml"
LOCAL = BASE / "unixnu.local.toml"
TRUST = DEVICE / "out/apple-inputs/original-static-system.bundle"
GPU_ADDON = DEVICE / ".cache/firmware/adreno/gpuaddon.bin"
OWNER_TRUST = DEVICE / ".cache/firmware/adreno/owner-trust.bundle"
SEED = DEVICE / "out/apple-inputs/data.ls-dirs-20261201.dbr"
FD = UEFI / "Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
DTB = DEVICE / ".cache/firmware/dtb/sm8250-xiaomi-enuma.dtb"
BOOT_BUDGET = 201326592
# Source: UniXNU/docs/zh/devices/sirius-huajifruit.md#L69,L388-L389
COREUI_TEXT_FIXUP = "dyld_shared_cache_arm64.11,34f3b84,979701944914d794,e0031faa4914d794"
# Temporary diagnostic bypass: CoreServices F7 (0x187d8a9a4, Loading handler preferences)
# bl 0x187d8d610 -> nop so lsd takes the NULL fallback ("Handler prefs NOT found, will use empty array")
# instead of blocking on com.apple.launchservices.prefs-%p workqueue.
LS_PREFS_TEXT_FIXUP = "dyld_shared_cache_arm64.03,fde9a4,1b0b0094,1f2003d5"
# Temporary diagnostic bypass: CoreServices block_invoke.752 (0x187d0aa30, LSEnumerateAndRegisterAllBundles)
# bl dispatch_semaphore_wait(DISPATCH_TIME_FOREVER) -> nop after triggerRegistrationForContainerizedContentWithOptions:completion:
# (return value is ignored; containerized user content is empty on seed).
LS_CONTAINER_WAIT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,f5ea30,0a470394,1f2003d5"
# Temporary diagnostic bypass: ManagedConfiguration (0x1a32f12ec, -[MCProfileConnection(CloudConfiguration) shouldShowCloudConfigurationUI])
# mov w0, #0; ret so SpringBoard SBSetupManager skips synchronous XPC wait on profiled migration.
MC_CLOUD_UI_TEXT_FIXUP = "dyld_shared_cache_arm64.11,360d2ec,ffc301d1f85f03a9,00008052c0035fd6"
# Temporary diagnostic bypass: ChronoServices (0x19477b74c, -[CHSWidgetExtensionProvider _lock_loadContentInitiallySynchronouslyIfNecessary])
# ret (void) so SBHIconManager skips synchronous XPC wait on chronod (disabled under sheng-lite=2).
CHS_WIDGET_SYNC_TEXT_FIXUP = "dyld_shared_cache_arm64.05,6ce374c,ff8301d1,c0035fd6"
KERNEL_ARGS = (
    "-v", "serial=3", "pmgr=2", "native-ufs-root=1", "sheng-pmgr=2",
    "offline-mobile-graphics-load=1", "offline-legacy-register=1", "offline-legacy-phase=4",
    "offline-legacy-gop=1", "offline-legacy-pm=1", "offline-legacy-validate=1",
    "offline-legacy-transfer=1", "offline-legacy-cpu-present=1", "sheng-vsync=120",
    "sheng-vsync-fixed=1", "sheng-fb-gpu=1",
    "sheng-aks=1", "amfi_get_out_of_my_way=1", "sheng-disable-watchdogd=1", "sheng-lite=2", "-no_corpses",
    "sheng-no-lc=1", "enuma-cpufreq=2",
    "sheng-staged-apps=1", "sheng-touch-hid=1", "dk=0", "sheng-smp=1", "armcpu-diagnostics=1",
    "armcpu-self-ipi=1", "boot-progress=2", "enuma-live-banner=1", "enuma-gpu=1", "trace=1", "trace_wrap=1",
    "trace_typefilter=S0x2b8a", "text-fixup0=backboardd,23bcc,03cd0114,c0035fd6",
    "text-fixup1=backboardd,8ba08,452f0094,1f2003d5", "sheng-data-persist=2",
)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def validate_audit(kernel, report):
    audit = json.loads(report.read_text())
    if (audit["images"]["second_prelink"] != sha(kernel)
            or any(audit[group]["linked_slots"] !=
                   {"checked": count, "passed": count, "first_failure": None}
                   for group, count in (("display", 358), ("hid", 207), ("pmgr", 340)))):
        raise ValueError("ABI audit does not match the requested final kernel")


def context(out, step, source):
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu.cli import parser
    from unixnu.config import Context
    overlay = out / "device"
    overlay.mkdir()
    if step == "payload":
        (overlay / "board.toml").write_text(BOARD.read_text() + "\n" + ADT_PROFILE.read_text())
    else:
        (overlay / "board.toml").symlink_to(BOARD)
    for name in ("configs", "dts", "feeds.toml", "unixnu.lock"):
        (overlay / name).symlink_to(DEVICE / name, target_is_directory=(DEVICE / name).is_dir())
    home, temporary = out / "home", out / "tmp"
    home.mkdir()
    temporary.mkdir()
    os.environ.clear()
    os.environ.update(HOME=str(home), TMPDIR=str(temporary), PATH="/usr/bin:/bin",
                      LC_ALL="C", TZ="UTC", PYTHONDONTWRITEBYTECODE="1")
    common = ["-D", str(overlay), "--out", str(out / "unixnu"), "--config", str(LOCAL),
              "--local-module", f"soc:sm8250={SOC}"]
    if step == "payload":
        trust_args = (["--owner-trust-cache", str(OWNER_TRUST)]
                      if OWNER_TRUST.exists() else ["--trust-cache", str(TRUST)])
        addon_args = ["--gpu-addon", str(GPU_ADDON)] if GPU_ADDON.exists() else []
        argv = ["payload", *common, "--kernel", str(source), *trust_args, *addon_args,
                "--data-ramdisk", str(SEED)]
    else:
        argv = ["bootimg", *common, "--uefi", str(UEFI), "--fd", str(FD), "--dtb", str(DTB),
                "--ramdisk", str(source), "-o", str(out / "boot.img")]
    ctx = Context(parser().parse_args(argv))
    ctx.refuse_example()
    if (ctx.profile_roots["os"] != BASE / "profiles/os/ipados-17.7.11-21H461"
            or ctx.profile_roots["arch"] != BASE / "profiles/arch/arm64"):
        raise ValueError("packaging requires iPadOS 17.7.11 on arm64")
    return ctx


def build_seeded_payload(ctx, kernel, seed):
    from unixnu import devicetree, payload
    calls = []

    def urandom(size):
        if size != 256 or calls:
            raise ValueError("unexpected ADT random-seed request")
        calls.append(size)
        return seed

    original = devicetree.os
    devicetree.os = SimpleNamespace(urandom=urandom)
    try:
        payload.build(ctx, kernel)
    finally:
        devicetree.os = original
    if calls != [256]:
        raise ValueError("ADT generator did not consume the declared random seed")


def payload_step(out, kernel, audit, random_file, random_sha256):
    seed = random_file.read_bytes()
    if len(seed) != 256 or hashlib.sha256(seed).hexdigest() != random_sha256:
        raise ValueError("ADT random seed does not match the declared input")
    if audit is not None:
        validate_audit(kernel, audit)
    out.mkdir()
    ctx = context(out, "payload", kernel)
    kernel_args = list(KERNEL_ARGS)
    if GPU_ADDON.exists() and "sheng-gpu-addon=1" not in kernel_args:
        kernel_args.append("sheng-gpu-addon=1")
    ctx.board["payload"]["kernel_args"] = kernel_args
    text_fixups = list(ctx.board["payload"].get("text_fixups", ()))
    for fixup in (LS_PREFS_TEXT_FIXUP, LS_CONTAINER_WAIT_TEXT_FIXUP,
                  MC_CLOUD_UI_TEXT_FIXUP, CHS_WIDGET_SYNC_TEXT_FIXUP):
        if fixup not in text_fixups:
            text_fixups.append(fixup)
    ctx.board["payload"]["text_fixups"] = text_fixups
    from unixnu import payload
    build_seeded_payload(ctx, kernel, seed)
    _, image, report = payload.paths(ctx)
    shutil.copyfile(image, out / "payload.img")
    shutil.copyfile(report, out / "payload.json")


def ramdisk_step(out, image, report):
    if json.loads(report.read_text())["payload_sha256"] != sha(image):
        raise ValueError("payload report SHA-256 mismatch")
    out.mkdir()
    ramdisk = out / "ramdisk.img"
    shutil.copyfile(image, ramdisk)
    (out / "ramdisk.json").write_text(json.dumps(
        {"scope": "payload-as-ramdisk", "sha256": sha(ramdisk), "bytes": ramdisk.stat().st_size}) + "\n")


def bootimg_step(out, ramdisk, report):
    if json.loads(report.read_text())["sha256"] != sha(ramdisk):
        raise ValueError("ramdisk report SHA-256 mismatch")
    out.mkdir()
    ctx = context(out, "bootimg", ramdisk)
    from unixnu import bootimg
    image = out / "boot.img"
    bootimg.build(ctx, UEFI, FD, DTB, ramdisk, image)
    if image.stat().st_size > BOOT_BUDGET:
        raise ValueError("boot image exceeds the enuma boot partition budget")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=("payload", "ramdisk", "bootimg"))
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--prelink", type=Path, nargs=2)
    parser.add_argument("--audit", type=Path)
    parser.add_argument("--input", type=Path, nargs=2)
    parser.add_argument("--adt-random-file", type=Path)
    parser.add_argument("--adt-random-sha256")
    args = parser.parse_args()
    try:
        if args.step == "payload":
            if (args.prelink is None or args.input is not None
                    or args.adt_random_file is None or args.adt_random_sha256 is None):
                parser.error("payload requires --prelink and a declared ADT random seed")
            payload_step(args.output, args.prelink[0], args.audit,
                         args.adt_random_file, args.adt_random_sha256)
        elif (args.input is None or args.prelink is not None or args.audit is not None
              or args.adt_random_file is not None or args.adt_random_sha256 is not None):
            parser.error(f"{args.step} requires --input")
        elif args.step == "ramdisk":
            ramdisk_step(args.output, *args.input)
        else:
            bootimg_step(args.output, *args.input)
    except (OSError, ValueError, KeyError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
