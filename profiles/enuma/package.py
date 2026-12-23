#!/usr/bin/env python3
"""Assemble a fresh ARKV payload, ramdisk and Android boot image."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
from types import SimpleNamespace


sys.path.insert(0, str(Path(__file__).resolve().parent))
from unixnu_pin import resolve_and_verify_unixnu_base

DEVICE = Path(__file__).resolve().parents[2]
BASE = resolve_and_verify_unixnu_base(DEVICE)
SOC = DEVICE.parent / "UniXNU-sm8250-common"
UEFI = DEVICE.parent / "uefi-enuma"
BOARD = DEVICE / "configs/enuma_ufs_boot.toml"
ADT_PROFILE = DEVICE / "profiles/enuma/adt-arkv.toml"
LOCAL = BASE / "unixnu.local.toml"
TRUST = DEVICE / "out/apple-inputs/original-static-system.bundle"
METAL_BACKEND = os.environ.get("ENUMA_METAL_BACKEND", "native").strip().lower()
if METAL_BACKEND not in ("adreno", "native"):
    raise ValueError(f"Unsupported ENUMA_METAL_BACKEND={METAL_BACKEND!r} (expected 'adreno' or 'native')")
GPU_ADDON = DEVICE / (
    ".cache/firmware/adreno/gpuaddon-nativemetal.bin"
    if METAL_BACKEND == "native"
    else ".cache/firmware/adreno/gpuaddon.bin"
)
OWNER_TRUST = DEVICE / (
    ".cache/firmware/adreno/owner-trust-nativemetal.bundle"
    if METAL_BACKEND == "native"
    else ".cache/firmware/adreno/owner-trust.bundle"
)
SEED = DEVICE / "out/apple-inputs/data.ls-dirs-210g.dbr"
FD = UEFI / "Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
DTB = DEVICE / ".cache/firmware/dtb/sm8250-xiaomi-enuma.dtb"
BOOT_BUDGET = 201326592
# Temporary diagnostic bypass: CoreServices F7 (0x187d8a9a4, Loading handler preferences)
# bl 0x187d8d610 -> nop so lsd takes the NULL fallback ("Handler prefs NOT found, will use empty array")
# instead of blocking on com.apple.launchservices.prefs-%p workqueue.
LS_PREFS_TEXT_FIXUP = "dyld_shared_cache_arm64.03,fde9a4,1b0b0094,1f2003d5"
# Temporary diagnostic bypass: CoreServices block_invoke.752 (0x187d0aa30, LSEnumerateAndRegisterAllBundles)
# bl dispatch_semaphore_wait(DISPATCH_TIME_FOREVER) -> nop after triggerRegistrationForContainerizedContentWithOptions:completion:
# (return value is ignored; containerized user content is empty on seed).
LS_CONTAINER_WAIT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,f5ea30,0a470394,1f2003d5"
# Temporary diagnostic bypass: backboardd _CoreAccessoriesInitForHID.
# (BB_PRESENTER_TEXT_FIXUP and CHS_WIDGET_SYNC_TEXT_FIXUP removed: EnumaFirstBootPrefs + sheng-lite=1 + sheng-aks=1.)
BB_COREACC_TEXT_FIXUP = "backboardd,23bcc,03cd0114,c0035fd6"
# Qualified telemetry-only omission: CoreBrightness -[CBSliderCommitTelemetry fillEntry:...] (0x1b625c088)
# str x0, [sp, #72] -> str xzr, [sp, #72] so scalar DisplayBrightness from DisplayOpen does not throw
# -[__NSCFNumber objectForKey:@"NitsPhysical"] on brightness slider release after sleep/wake.
CB_SLIDER_TELEMETRY_TEXT_FIXUP = "dyld_shared_cache_arm64.17,29e8088,e02700f9,ff2700f9"
# Portrait 768pt keyboard width & .?123 fix (restored from 4a21db2):
# UIKitCore UIKBScreenTraits idiom lookup (0x18a1a11c4, file_off 0x33f51c4).
# At 1536x2458 @2x (768x1229 pt), w+h=1997 >= 1946, so mov w9, #6 -> mov w9, #0 skips the
# scaled-compatibility idiom downgrade loop (26/24) and stays on native UIUserInterfaceIdiomPad (1),
# fixing both initial right-shift and .?123 / Emoji keyplane switching.
UIKB_TRAITS_800PT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,33f51c4,c9008052,09008052"
# PUIPrivacyController::refreshLocationServicesAvailable (dyld_shared_cache_arm64.27, VA 0x1d9cc4e5c):
# cbz x23, +44 -> b +44 so CommCenter XPC error falls through with nil subscriptions and caches @YES.
PUI_LOCATION_AVAIL_TEXT_FIXUP = "dyld_shared_cache_arm64.27,50ece5c,770100b4,0b000014"
# CMCapture FigFlashlight (dyld_shared_cache_arm64.13) -> syscall 535 enuma_torch(level * 1000).
# Derived from shinyquagsire23-UniXNU-pdx203/board.toml:263-276 (BSD-2-Clause-Patent, same 21H461 donor).
FIG_FLASHLIGHT_TEXT_FIXUPS = (
    "dyld_shared_cache_arm64.13,21cac4,f44fbea9fd7b01a9,20008052c0035fd6",
    "dyld_shared_cache_arm64.13,21cecc,ffc301d1fa6702a9,00008052c0035fd6",
    "dyld_shared_cache_arm64.13,21d128,c01e40f9800100b428642290089540f9,097d80522101221e0109211e2000381e",
    "dyld_shared_cache_arm64.13,21d138,020140f9e30313aa103f1594f70300aa,f04280d2011000d4070000141f2003d5",
    "dyld_shared_cache_arm64.13,21d148,e00315aa0041201ee10317aaa907ff97,1f2003d51f2003d51f2003d51f2003d5",
    "dyld_shared_cache_arm64.13,21d158,57020035,1f2003d5",
    "dyld_shared_cache_arm64.13,21ce54,e8d920b000cd46f9a1561594821a40f9,200080521f2003d51f2003d51f2003d5",
    "dyld_shared_cache_arm64.13,21ce64,af941494,1f2003d5",
)
# 1536x2458 @2x (768x1229 pt, exact Entry 0 768pt iPad width, 0.02% distortion, 6144B exact 256B-aligned pitch).
KERNEL_ARGS = (
    "-v", "serial=3", "pmgr=2", "native-ufs-root=1", "sheng-pmgr=2",
    "offline-mobile-graphics-load=1", "offline-legacy-register=1", "offline-legacy-phase=4",
    "offline-legacy-gop=1", "offline-legacy-pm=1", "offline-legacy-validate=1",
    "offline-legacy-transfer=1", "offline-legacy-cpu-present=1", "sheng-vsync=120",
    "sheng-vsync-fixed=1", "sheng-fb-gpu=1", "fb-gpu=1", "sheng-dpu-scanout=2",
    "fb-logical-w=1536", "fb-logical-h=2458", "dpu-scale=1", "dpu-ubwc=1",
    "sheng-aks=1", "amfi_get_out_of_my_way=1", "sheng-disable-watchdogd=1", "sheng-lite=1", "-no_corpses", "-no_slto_panic",
    "ml-timeout-lock-panic-scale=40", "kt_fixed_zones=120", "use_contiguous_hint=0",
    "sheng-no-lc=1", "enuma-cpufreq=2",
    "sheng-staged-apps=1", "sheng-touch-hid=1", "dk=0", "sheng-smp=1", "smp=1", "armcpu-diagnostics=1",
    "armcpu-self-ipi=1", "armcpu-edge=1", "armcpu-psci-idle=0", "boot-progress=2", "enuma-gpu=1", "enuma-usb-cdc=1", "enuma-usb-pc-icl-ma=1500", "enuma-wifi=1", "enuma-bt=1",
    "enuma-camera=1", "sheng-data-persist=2", "sheng-data-auto-init=1",
    "sched_preemption_disable_debug_mode=0", "interrupt-masked-debug-mode=0", "validation_disables=0x11040",
    "wallpaper-freeze=1",
)
PERF_OMIT_KERNEL_ARGS = frozenset({
    "enuma-live-banner=1",
    "-v",
    "serial=3",
    "armcpu-diagnostics=1",
})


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
    orig_write_volume = payload.write_volume
    captured = {"adt": None, "trust": None, "gpu_addon": None}

    def write_volume_with_ui_scale(stage, *args, **kwargs):
        stage_path = Path(stage)
        payloads_dir = stage_path / "EFI/UniXNU/Payloads"
        adt_file = payloads_dir / "kernel.macho.adt"
        if adt_file.is_file():
            captured["adt"] = adt_file.read_bytes()
        trust_file = payloads_dir / "kernel.macho.trustcache"
        if trust_file.is_file():
            captured["trust"] = trust_file.read_bytes()
        addon_file = payloads_dir / "kernel.macho.gpuaddon"
        if addon_file.is_file():
            captured["gpu_addon"] = addon_file.read_bytes()
        toml_path = stage_path / "EFI/UniXNU/unixnu.toml"
        if toml_path.is_file():
            text = toml_path.read_text()
            if "\n[ui]\n" not in text and not text.startswith("[ui]\n"):
                toml_path.write_text(text + "[ui]\nscale = 2\n")
        return orig_write_volume(stage, *args, **kwargs)

    devicetree.os = SimpleNamespace(urandom=urandom)
    payload.write_volume = write_volume_with_ui_scale
    try:
        payload.build(ctx, kernel)
    finally:
        devicetree.os = original
        payload.write_volume = orig_write_volume
    if calls != [256]:
        raise ValueError("ADT generator did not consume the declared random seed")
    return captured


def run_adt_gate(captured):
    adt_bytes = captured["adt"] if isinstance(captured, dict) else captured
    trust_bytes = captured.get("trust") if isinstance(captured, dict) else None
    gpu_addon_bytes = captured.get("gpu_addon") if isinstance(captured, dict) else None
    if adt_bytes is None:
        raise ValueError("ADT gate failure: kernel.macho.adt was not produced in payload stage")
    gate_path = DEVICE / "scripts/validate_enuma_adt_gate.py"
    spec = importlib.util.spec_from_file_location("validate_enuma_adt_gate", gate_path)
    gate = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = gate
    spec.loader.exec_module(gate)
    gate.validate_adt_gate(
        adt_bytes=adt_bytes,
        dts_path=DEVICE / "dts/enuma.dts",
        board_toml_path=BOARD,
        trust_bytes=trust_bytes,
        gpu_addon_bytes=gpu_addon_bytes,
        check_payload_pairing=isinstance(captured, dict),
    )


def payload_step(out, kernel, audit, random_file, random_sha256, diag_level=2):
    seed = random_file.read_bytes()
    if len(seed) != 256 or hashlib.sha256(seed).hexdigest() != random_sha256:
        raise ValueError("ADT random seed does not match the declared input")
    if audit is not None:
        validate_audit(kernel, audit)
    out.mkdir()
    ctx = context(out, "payload", kernel)
    kernel_args = list(KERNEL_ARGS)
    if diag_level == 0:
        kernel_args = [arg for arg in kernel_args if arg not in PERF_OMIT_KERNEL_ARGS]
    if GPU_ADDON.exists() and "sheng-gpu-addon=1" not in kernel_args:
        kernel_args.append("sheng-gpu-addon=1")
    ctx.board["payload"]["kernel_args"] = kernel_args
    text_fixups = list(ctx.board["payload"].get("text_fixups", ()))
    for fixup in (LS_PREFS_TEXT_FIXUP, LS_CONTAINER_WAIT_TEXT_FIXUP,
                  BB_COREACC_TEXT_FIXUP, CB_SLIDER_TELEMETRY_TEXT_FIXUP,
                  UIKB_TRAITS_800PT_TEXT_FIXUP, PUI_LOCATION_AVAIL_TEXT_FIXUP,
                  *FIG_FLASHLIGHT_TEXT_FIXUPS):
        if fixup not in text_fixups:
            text_fixups.append(fixup)
    ctx.board["payload"]["text_fixups"] = text_fixups
    from unixnu import payload
    adt_bytes = build_seeded_payload(ctx, kernel, seed)
    run_adt_gate(adt_bytes)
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
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    parser.add_argument("--metal-backend", choices=("adreno", "native"),
                        default=os.environ.get("ENUMA_METAL_BACKEND", "native").strip().lower())
    args = parser.parse_args()
    global GPU_ADDON, OWNER_TRUST
    if args.metal_backend == "native":
        GPU_ADDON = DEVICE / ".cache/firmware/adreno/gpuaddon-nativemetal.bin"
        OWNER_TRUST = DEVICE / ".cache/firmware/adreno/owner-trust-nativemetal.bundle"
    else:
        GPU_ADDON = DEVICE / ".cache/firmware/adreno/gpuaddon.bin"
        OWNER_TRUST = DEVICE / ".cache/firmware/adreno/owner-trust.bundle"
    try:
        if args.step == "payload":
            if (args.prelink is None or args.input is not None
                    or args.adt_random_file is None or args.adt_random_sha256 is None):
                parser.error("payload requires --prelink and a declared ADT random seed")
            payload_step(args.output, args.prelink[0], args.audit,
                         args.adt_random_file, args.adt_random_sha256,
                         diag_level=args.diag_level)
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
