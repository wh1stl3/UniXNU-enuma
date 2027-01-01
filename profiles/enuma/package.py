#!/usr/bin/env python3
"""Assemble a fresh ARKV payload, ramdisk and Android boot image."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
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
# Temporary diagnostic bypass: backboardd _CoreAccessoriesInitForHID.
# (BB_PRESENTER_TEXT_FIXUP and CHS_WIDGET_SYNC_TEXT_FIXUP removed: EnumaFirstBootPrefs + sheng-lite=1 + sheng-aks=1.)
BB_COREACC_TEXT_FIXUP = "backboardd,23bcc,03cd0114,c0035fd6"
# Qualified telemetry-only omission: CoreBrightness -[CBSliderCommitTelemetry fillEntry:...] (0x1b625c088)
# str x0, [sp, #72] -> str xzr, [sp, #72] so scalar DisplayBrightness from DisplayOpen does not throw
# -[__NSCFNumber objectForKey:@"NitsPhysical"] on brightness slider release after sleep/wake.
CB_SLIDER_TELEMETRY_TEXT_FIXUP = "dyld_shared_cache_arm64.17,29e8088,e02700f9,ff2700f9"
# Portrait 800pt / Landscape 1280pt keyboard width & .?123 fix (21H461 UIKitCore):
# 1) UIKBScreenTraits idiom lookup (0x18a1a11c4, file_off 0x33f51c4):
#    mov w9, #6 -> mov w9, #1 so Entry 0 (768x1024 -> idiom 0x1a) matches instead of skipping
#    the loop (mov w9, #0 -> raw idiom 1).
# 2) Riven derived-keyboard builder (0x18a2aee40..0x18a2afba8):
#    At 1600x2560 @2x (800x1280 pt), long edge 1280.0 > 1210.0 (*(0x18b339e28)) sets w21=1
#    and jumps via 0x18a2af574 to the 12.9" iPad Pro non-Pro branch (0x18a2af694), bypassing
#    idiom 0x1a (0x18a2af8c4 -> 0x18a2afb40, Wildcat-Portrait 800x258 / Wildcat-Landscape 1280x343).
# 3) -[UIKeyboardPreferencesController enableProKeyboard] (0x18aaceaa4, file_off 0x3d22aa4):
#    Reads KeyboardUseProLayout pref or checks _referenceBounds.size.height == 1366.0 (subtype=2732).
#    Patch function entry (stp x22,x21; stp x20,x19) -> mov w0, #0; ret so it unconditionally
#    returns NO (4-row standard iPad keyboard via idiom 0x1a, no number row / Tab).
UIKB_TRAITS_800PT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,33f51c4,c9008052,29008052"
UIKB_RIVEN_1280PT_TEXT_FIXUPS = (
    "dyld_shared_cache_arm64.03,350348c,f5d79f1a,15008052",
    "dyld_shared_cache_arm64.03,350356c,e8c79f1a,28008052",
)
UIKB_DISABLE_PRO_LAYOUT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,3d22aa4,f657bda9f44f01a9,00008052c0035fd6"
# PUIPrivacyController::refreshLocationServicesAvailable (dyld_shared_cache_arm64.27, VA 0x1d9cc4e5c):
# cbz x23, +44 -> b +44 so CommCenter XPC error falls through with nil subscriptions and caches @YES.
PUI_LOCATION_AVAIL_TEXT_FIXUP = "dyld_shared_cache_arm64.27,50ece5c,770100b4,0b000014"
# SBApplication::_bypassesClassicMode (dyld_shared_cache_arm64.25, VA 0x1cf9ae14c, file_off 0x191a14c):
# (800, 1280) is absent from Apple's hardcoded iPad screen-size table in _classicModeFromSupportedTypes,
# forcing native iPad apps (QuarkHD, WeChat) into 768x1024 classic mode and iPhone apps into phone modes.
# Return YES unconditionally so every app receives the full native 800x1280 pt (1600x2560 px) scene.
SB_BYPASS_CLASSIC_MODE_TEXT_FIXUP = "dyld_shared_cache_arm64.25,191a14c,f44fbea9fd7b01a9,20008052c0035fd6"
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
# CommCenter (21H461) postponement-ticket bypass: b 0x100fa5aa0 when Apple ticket is absent.
COMMCENTER_POSTPONEMENT_TEXT_FIXUP = "CommCenter,fa5a78,a0000036,0a000014"
# AVFCapture _AVGestaltGetDeviceFeatures (dyld_shared_cache_arm64.11, VA 0x1a3383524, off 0x369f524):
# hw.model="xiaomi,enuma" misses the 43-entry table and bails out leaving AVGQ empty
# (isBackCameraSupported=NO -> Camera.app asks for Front -> nil). Patch b 0x1a338464c ->
# mov x26, #0x180 so unknown models fall back to entry [24] "J120-J121" with zero CMCapture/ISP impact.
AVGQ_J120_FALLBACK_TEXT_FIXUP = "dyld_shared_cache_arm64.11,369f524,4a040014,1a3080d2"
# 1600x2560 @2x (800x1280 pt, 1:1 native panel, zero scaling, 6400B exact 256B-aligned pitch).
_BOOT_ARGS_CFG = json.loads((DEVICE / "profiles/enuma/boot_args.json").read_text())
KERNEL_ARGS = tuple(_BOOT_ARGS_CFG["kernel_args"])
PERF_OMIT_KERNEL_ARGS = frozenset(_BOOT_ARGS_CFG["perf_omit_kernel_args"])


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
    if step == "payload" and "enuma-bb-cc=1" in KERNEL_ARGS:
        adt_cfg = ctx.board.setdefault("adt", {})
        root_str = adt_cfg.setdefault("root", {}).setdefault("string", {})
        prod_cfg = adt_cfg.setdefault("product", {})
        root_str["target-type"] = "J121"
        root_str["target-sub-type"] = "J121AP"
        root_str["model"] = "iPad7,2"
        prod_cfg.setdefault("string", {})["baseband-chipset"] = "mav16"
        prod_cfg["string"]["compatible-device-fallback"] = "iPad6,8"
        prod_cfg.setdefault("u32", {})["personal-hotspot"] = 1
        prod_cfg["u32"]["sms"] = 1
        prod_cfg["u32"]["gps-capable"] = 1
        prod_cfg.setdefault("bytes", {})["product-id"] = "61792bce3a5be8617c44a83566e6f637ab611a67"
        adt_cfg.setdefault("chosen", {}).setdefault("u32", {})["coachz-baseband"] = 1
    return ctx


def _inject_baseband_adt_node(adt_bytes: bytes) -> bytes:
    import struct as _st
    n_props, n_children = _st.unpack_from("<II", adt_bytes, 0)
    props = [
        ("name", b"baseband\0"),
        ("device_type", b"baseband\0"),
        ("compatible", b"baseband,n41\0"),
        ("class", _st.pack("<I", 3)),
        ("euicc-chip-id", _st.pack("<I", 2)),
        ("imeisv", _st.pack("<I", 60)),
    ]
    def _enc(k: str, v: bytes) -> bytes:
        return _st.pack("<32sI", k.encode("ascii"), len(v)) + v + (b"\0" * (-len(v) % 4))
    bb_node = _st.pack("<II", len(props), 0) + b"".join(_enc(k, v) for k, v in props)
    out = bytearray(adt_bytes)
    _st.pack_into("<II", out, 0, n_props, n_children + 1)
    out.extend(bb_node)
    return bytes(out)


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


def _write_dynamic_payload_files(ctx, kernel, seed, stage, line):
    from unixnu import devicetree, kernel as kernel_step, payload
    from unixnu.util import run as unixnu_run

    spec = ctx.board["payload"]
    payloads = stage / "EFI/UniXNU/Payloads"
    payloads.mkdir(parents=True, exist_ok=True)
    kernel_out = payloads / "kernel.macho"
    if spec.get("panic_screen") or spec.get("entry_probe_reset_delay"):
        shutil.copyfile(kernel, kernel_out)
        probe = (["--reset-delay", str(int(spec["entry_probe_reset_delay"]))]
                 if spec.get("entry_probe_reset_delay") else ["--no-reset"])
        screen = ["--panic-screen"] if spec.get("panic_screen") else []
        if spec.get("entry_probe_reset_delay") and spec.get("entry_probe_reset_after"):
            probe += [
                "--reset-after", spec["entry_probe_reset_after"],
                "--in", spec.get("entry_probe_reset_in", "_arm_init"),
                "--occurrence", str(int(spec.get("entry_probe_reset_occurrence", 1))),
            ]
            if spec.get("entry_probe_reset_before"):
                probe.append("--reset-before")
        unixnu_run(
            ["python3", ctx.tree / "scripts/patch-xnu-entry-probe.py", kernel_out, *screen, *probe],
            cwd=ctx.tree,
            env=dict(os.environ, UNIXNU_UEFI=str(ctx.uefi or "")),
            log_file=ctx.logs / "payload-patch.log",
        )
        if b"_source_corecrypto14_bootstrap\0" in Path(kernel).read_bytes():
            boot_args = " ".join([line, *spec.get("install", {}).get("confirm_args", [])])
            unixnu_run(
                ["python3", ctx.tree / "scripts/seal-source-crypto-kernel.py", kernel_out, "--kernel-args", boot_args],
                cwd=ctx.tree,
                env=dict(os.environ, **kernel_step.version_env({}, ctx)),
                log_file=ctx.logs / "payload-seal.log",
            )
    else:
        try:
            os.link(kernel, kernel_out)
        except OSError:
            shutil.copyfile(kernel, kernel_out)

    adt_out = payloads / "kernel.macho.adt"
    calls = []

    def urandom(size):
        if size != 256 or calls:
            raise ValueError("unexpected ADT random-seed request")
        calls.append(size)
        return seed

    original = devicetree.os
    devicetree.os = SimpleNamespace(urandom=urandom)
    try:
        adt = spec.get("adt", {})
        chip_seed = getattr(ctx.args, "unique_chip_id", None) or os.environ.get("UNIXNU_UNIQUE_CHIP_ID")
        data_present = SEED.is_file()
        trust_present = OWNER_TRUST.is_file() or TRUST.is_file()
        addon_present = GPU_ADDON.is_file()
        if ctx.schema_version == 2:
            dtb = devicetree.compile_hardware(ctx)
            adt_bytes = devicetree.generate(
                dtb, ctx.board, unique_chip_id=chip_seed,
                data=data_present, trust=trust_present, addon=addon_present, root_policies=False,
            )
            if "enuma-bb-cc=1" in KERNEL_ARGS:
                adt_bytes = _inject_baseband_adt_node(adt_bytes)
            adt_out.write_bytes(adt_bytes)
        else:
            command = [
                "python3", ctx.tree / adt["tool"],
                "--output", adt_out,
                "--dram-size", str(spec["dram_size"]),
            ]
            for key, flag in (
                ("owned_memory_size", "--owned-memory-size"),
                ("root_match_volume_uuid", "--root-match-volume-uuid"),
                ("chip_id", "--chip-id"),
                ("cpu_regs", "--cpu-regs"),
                ("psci_method", "--psci-method"),
            ):
                if adt.get(key) is not None:
                    command += [flag, str(adt[key])]
            if chip_seed:
                command += ["--unique-chip-id", chip_seed]
            if data_present:
                command.append("--packed-data-ramdisk" if adt.get("packed_data_ramdisk") else "--data-ramdisk")
            if trust_present:
                command.append("--trust-cache")
            if addon_present:
                command.append("--gpu-addon")
            if adt.get("ipad_identity"):
                command.append("--ipad-identity")
            if data_present and adt.get("persistent_data"):
                command.append("--persistent-data")
            for fixup in spec.get("text_fixups", []):
                if not re.fullmatch(
                    r"[A-Za-z0-9_.\-]{1,63},[0-9a-fA-F]{1,16},(?:[0-9a-fA-F]{2}){1,16},(?:[0-9a-fA-F]{2}){1,16}",
                    fixup,
                ) or len(fixup) >= 160:
                    raise ValueError(f"malformed text fixup in board.toml [payload] text_fixups: {fixup}")
                command += ["--text-fixup", fixup]
            unixnu_run(
                command,
                cwd=ctx.tree,
                env=dict(os.environ, UNIXNU_UEFI=str(ctx.uefi or "")),
                log_file=ctx.logs / "payload-adt.log",
            )
            adt_bytes = adt_out.read_bytes()
    finally:
        devicetree.os = original
    if ctx.schema_version == 2 and calls != [256]:
        raise ValueError("ADT generator did not consume the declared random seed")

    data_present = SEED.is_file()
    initrd = 'initrd = "Payloads/scratch-data.img"\n' if data_present else ""
    loader = "" if spec.get("loader", "firmware") == "firmware" else '[[driver]]\npath = "Payloads/DarwinBoot.efi"\n'
    config = (
        f'version = 1\n[boot]\ntimeout = {spec.get("timeout", 3)}\ndefault = "xnu"\n[kits]\nautoload = false\n{loader}'
        f'[[entry]]\nid = "xnu"\ntitle = "{spec.get("title", "UniXNU")}"\ntype = "xnu"\npath = "Payloads/kernel.macho"\n{initrd}'
        f'args = "{line}"\n'
    )
    install = spec.get("install")
    if install:
        titles, extra = install.get("confirm_titles", []), install.get("confirm_args", [])
        if not install.get("confirm") or not titles or len(titles) != len(extra):
            raise ValueError("board.toml [payload.install] needs confirm and equally long confirm_titles and confirm_args")
        config += (
            f'[[entry]]\nid = "install"\ntitle = {json.dumps(install.get("title", "Install and boot"))}\n'
            f'confirm = {json.dumps(install["confirm"])}\nconfirm_titles = {json.dumps(titles)}\nconfirm_args = {json.dumps(extra)}\n'
            f'type = "xnu"\npath = "Payloads/kernel.macho"\n{initrd}args = "{line}"\n'
        )
    config += (
        '[[entry]]\nid = "reset"\ntitle = "Restart"\ntype = "action"\naction = "reset"\n'
        '[[entry]]\nid = "shutdown"\ntitle = "Power off"\ntype = "action"\naction = "shutdown"\n'
    )
    if spec.get("tools"):
        config += '[[entry]]\nid = "tools"\ntitle = "Tools"\ntype = "action"\naction = "tools"\n'
    if "\n[ui]\n" not in config and not config.startswith("[ui]\n"):
        config += "[ui]\nscale = 2\n"
    toml_out = stage / "EFI/UniXNU/unixnu.toml"
    toml_out.write_text(config)
    for path in (stage, stage / "EFI", stage / "EFI/UniXNU", payloads, kernel_out, adt_out, toml_out):
        os.utime(path, (payload.EPOCH, payload.EPOCH))
    return kernel_out, adt_out, toml_out, adt_bytes


def payload_base_step(out):
    out.mkdir()
    ctx = context(out, "payload", Path("/dev/null"))
    from unixnu import payload

    spec = ctx.board["payload"]
    size_mib = int(spec.get("size_mib", 192))
    label = spec.get("volume", "UNIXNU")[:11]
    stage = out / "stage"
    payloads = stage / "EFI/UniXNU/Payloads"
    payloads.mkdir(parents=True)

    trust_src = OWNER_TRUST if OWNER_TRUST.exists() else (TRUST if TRUST.exists() else None)
    assets = {}
    if trust_src is not None:
        dst = payloads / "kernel.macho.trustcache"
        shutil.copyfile(trust_src, dst)
        assets["trust_cache_sha256"] = sha(dst)
    if GPU_ADDON.exists():
        dst = payloads / "kernel.macho.gpuaddon"
        shutil.copyfile(GPU_ADDON, dst)
        assets["gpu_addon_sha256"] = sha(dst)
    if SEED.exists():
        dst = payloads / "scratch-data.img"
        shutil.copyfile(SEED, dst)
        assets["data_ramdisk_sha256"] = sha(dst)

    for path in [stage, *stage.rglob("*")]:
        os.utime(path, (payload.EPOCH, payload.EPOCH))

    base_content_bytes = sum(p.stat().st_size for p in stage.rglob("*") if p.is_file())
    image = out / "payload-base.img"
    payload.write_volume(stage, image, label, size_mib)
    shutil.rmtree(stage)
    report = {
        "scope": "payload-base",
        "size_mib": size_mib,
        "volume": label,
        "base_content_bytes": base_content_bytes,
        "payload_base_sha256": sha(image),
        "payload_base_bytes": image.stat().st_size,
        **assets,
    }
    (out / "payload-base.json").write_text(json.dumps(report, indent=2) + "\n")


def payload_step(out, kernel, audit, random_file, random_sha256, diag_level=2, base=None):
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
    for fixup in (LS_PREFS_TEXT_FIXUP,
                  BB_COREACC_TEXT_FIXUP, CB_SLIDER_TELEMETRY_TEXT_FIXUP,
                  UIKB_TRAITS_800PT_TEXT_FIXUP, *UIKB_RIVEN_1280PT_TEXT_FIXUPS,
                  UIKB_DISABLE_PRO_LAYOUT_TEXT_FIXUP,
                  PUI_LOCATION_AVAIL_TEXT_FIXUP,
                  SB_BYPASS_CLASSIC_MODE_TEXT_FIXUP,
                  AVGQ_J120_FALLBACK_TEXT_FIXUP,
                  COMMCENTER_POSTPONEMENT_TEXT_FIXUP,
                  *FIG_FLASHLIGHT_TEXT_FIXUPS):
        if fixup not in text_fixups:
            text_fixups.append(fixup)
    ctx.board["payload"]["text_fixups"] = text_fixups
    from unixnu import payload

    if base is not None:
        base_img, base_report_path = base
        base_report = json.loads(base_report_path.read_text())
        if base_report.get("scope") != "payload-base":
            raise ValueError("payload-base report scope mismatch")
        if base_img.stat().st_size != base_report["payload_base_bytes"]:
            raise ValueError("payload-base image size mismatch")
        line = payload.check_args(kernel_args)
        payload.check_native_root(
            kernel, kernel_args,
            bool(ctx.board.get("adt", {}).get("defaults", {}).get("u32", {}).get("vmm-present")),
        )
        stage = out / "dyn"
        kernel_out, adt_out, toml_out, adt_bytes = _write_dynamic_payload_files(
            ctx, kernel, seed, stage, line
        )
        trust_src = OWNER_TRUST if OWNER_TRUST.exists() else (TRUST if TRUST.exists() else None)
        trust_bytes = trust_src.read_bytes() if trust_src is not None else None
        addon_bytes = GPU_ADDON.read_bytes() if GPU_ADDON.exists() else None
        run_adt_gate({"adt": adt_bytes, "trust": trust_bytes, "gpu_addon": addon_bytes})

        size_mib = int(base_report["size_mib"])
        dynamic_bytes = kernel_out.stat().st_size + adt_out.stat().st_size + toml_out.stat().st_size
        total_bytes = int(base_report["base_content_bytes"]) + dynamic_bytes
        if total_bytes > size_mib * 1024 * 1024 * 0.95:
            raise ValueError(
                f"the payload files take {total_bytes >> 20} MiB; raise size_mib (now {size_mib}) in board.toml [payload]"
            )
        image = out / "payload.img"
        shutil.copyfile(base_img, image)
        env = dict(os.environ, MTOOLS_SKIP_CHECK="1", TZ="UTC")
        for src_path, dst_path in (
            (kernel_out, "::/EFI/UniXNU/Payloads/kernel.macho"),
            (adt_out, "::/EFI/UniXNU/Payloads/kernel.macho.adt"),
            (toml_out, "::/EFI/UniXNU/unixnu.toml"),
        ):
            subprocess.run(
                ["mcopy", "-o", "-m", "-i", str(image), str(src_path), dst_path],
                env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
        data_report = {
            "scope": "payload",
            "kernel_sha256": sha(kernel),
            "payload_kernel_sha256": sha(kernel_out),
            "adt_sha256": hashlib.sha256(adt_bytes).hexdigest(),
            "kernel_args": line,
            "trust_cache_sha256": base_report.get("trust_cache_sha256"),
            "gpu_addon_sha256": base_report.get("gpu_addon_sha256"),
            "data_ramdisk_sha256": base_report.get("data_ramdisk_sha256"),
            "payload_base_sha256": base_report["payload_base_sha256"],
            "payload_sha256": sha(image),
            "payload_bytes": image.stat().st_size,
            "hardware_tested": False,
        }
        (out / "payload.json").write_text(json.dumps(data_report, indent=2) + "\n")
        shutil.rmtree(stage)
        return

    adt_bytes = build_seeded_payload(ctx, kernel, seed)
    run_adt_gate(adt_bytes)
    _, image, report = payload.paths(ctx)
    shutil.copyfile(image, out / "payload.img")
    shutil.copyfile(report, out / "payload.json")


def ramdisk_step(out, image, report):
    meta = json.loads(report.read_text())
    expected = meta.get("payload_sha256")
    if expected is not None and expected != sha(image):
        raise ValueError("payload report SHA-256 mismatch")
    out.mkdir()
    ramdisk = out / "ramdisk.img"
    try:
        os.link(image, ramdisk)
    except OSError:
        shutil.copyfile(image, ramdisk)
    digest = expected if expected is not None else sha(ramdisk)
    (out / "ramdisk.json").write_text(json.dumps(
        {"scope": "payload-as-ramdisk", "sha256": digest, "bytes": ramdisk.stat().st_size}) + "\n")


def bootimg_step(out, ramdisk, report):
    meta = json.loads(report.read_text())
    expected_bytes = meta.get("payload_bytes", meta.get("bytes"))
    if expected_bytes is not None and ramdisk.stat().st_size != expected_bytes:
        raise ValueError("ramdisk/payload size mismatch")
    out.mkdir()
    ctx = context(out, "bootimg", ramdisk)
    from unixnu import bootimg
    image = out / "boot.img"
    bootimg.build(ctx, UEFI, FD, DTB, ramdisk, image)
    if image.stat().st_size > BOOT_BUDGET:
        raise ValueError("boot image exceeds the enuma boot partition budget")


def bootimg_direct_step(out, kernel, audit, random_file, random_sha256, base, diag_level=2):
    """Assemble dynamic payload overlay + ADT gate + boot.img in a single node.

    Avoids materializing and archiving an intermediate 172 MiB payload.img node
    output in buildkit's cache on every boot_args / kernel / ADT change.
    """
    out.mkdir()
    tmp_payload_dir = out / "_payload_tmp"
    payload_step(
        tmp_payload_dir, kernel, audit, random_file, random_sha256,
        diag_level=diag_level, base=base,
    )
    payload_img = tmp_payload_dir / "payload.img"
    payload_report = json.loads((tmp_payload_dir / "payload.json").read_text())
    boot_work = out / "_boot_tmp"
    boot_work.mkdir()
    try:
        ctx = context(boot_work, "bootimg", payload_img)
        from unixnu import bootimg
        image = out / "boot.img"
        bootimg.build(ctx, UEFI, FD, DTB, payload_img, image)
        if image.stat().st_size > BOOT_BUDGET:
            raise ValueError("boot image exceeds the enuma boot partition budget")
        boot_report = {
            "scope": "bootimg-direct",
            "kernel_sha256": payload_report["kernel_sha256"],
            "payload_kernel_sha256": payload_report["payload_kernel_sha256"],
            "adt_sha256": payload_report["adt_sha256"],
            "kernel_args": payload_report["kernel_args"],
            "payload_base_sha256": payload_report["payload_base_sha256"],
            "payload_sha256": payload_report["payload_sha256"],
            "payload_bytes": payload_report["payload_bytes"],
            "boot_sha256": sha(image),
            "boot_bytes": image.stat().st_size,
            "hardware_tested": False,
        }
        (out / "boot.json").write_text(json.dumps(boot_report, indent=2) + "\n")
    finally:
        shutil.rmtree(tmp_payload_dir, ignore_errors=True)
        shutil.rmtree(boot_work, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=("payload-base", "payload", "ramdisk", "bootimg"))
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--prelink", type=Path, nargs=2)
    parser.add_argument("--audit", type=Path)
    parser.add_argument("--base", type=Path, nargs=2)
    parser.add_argument("--input", type=Path, nargs=2)
    parser.add_argument("--adt-random-file", type=Path)
    parser.add_argument("--adt-random-sha256")
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=0)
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
        if args.step == "payload-base":
            payload_base_step(args.output)
        elif args.step == "payload":
            if (args.prelink is None or args.input is not None
                    or args.adt_random_file is None or args.adt_random_sha256 is None):
                parser.error("payload requires --prelink and a declared ADT random seed")
            payload_step(args.output, args.prelink[0], args.audit,
                         args.adt_random_file, args.adt_random_sha256,
                         diag_level=args.diag_level, base=args.base)
        elif args.step == "bootimg" and args.base is not None:
            if (args.prelink is None or args.input is not None
                    or args.adt_random_file is None or args.adt_random_sha256 is None):
                parser.error("direct bootimg requires --base, --prelink, and a declared ADT random seed")
            bootimg_direct_step(args.output, args.prelink[0], args.audit,
                                args.adt_random_file, args.adt_random_sha256,
                                args.base, diag_level=args.diag_level)
        elif (args.input is None or args.prelink is not None or args.audit is not None
              or args.adt_random_file is not None or args.adt_random_sha256 is not None):
            parser.error(f"{args.step} requires --input")
        elif args.step == "ramdisk":
            ramdisk_step(args.output, *args.input)
        else:
            bootimg_step(args.output, *args.input)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
