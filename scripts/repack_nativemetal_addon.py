#!/usr/bin/env python3
"""Swap NativeAdrenoMetal.bundle between zero-Vulkan NativeMetal A650 and AdrenoMetal backup."""
import argparse
import shutil
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR / "icloud"))
import repack_icloud_addon as ria  # noqa: E402

FW_DIR = SCRIPT_DIR.parent / ".cache/firmware/adreno"
DEFAULT_BUNDLE = SCRIPT_DIR.parent / "out/nm-a650-staging/NativeAdrenoMetal.bundle"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mode", choices=("native", "adreno"), required=True)
    ap.add_argument("--bundle", type=Path, default=DEFAULT_BUNDLE)
    ap.add_argument("--firmware-dir", type=Path, default=FW_DIR)
    ap.add_argument("--base-suffix", default="v63-adreno.bak")
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    addon = fw / ("gpuaddon-nativemetal.bin" if args.mode == "native" else "gpuaddon.bin")
    trust = fw / ("owner-trust-nativemetal.bundle" if args.mode == "native" else "owner-trust.bundle")
    addon_bak = fw / f"gpuaddon.bin.{args.base_suffix}"
    trust_bak = fw / f"owner-trust.bundle.{args.base_suffix}"

    if not addon_bak.is_file() or not trust_bak.is_file():
        raise FileNotFoundError(f"Missing AdrenoMetal backups in {fw}")

    if args.mode == "adreno":
        shutil.copyfile(addon_bak, addon)
        shutil.copyfile(trust_bak, trust)
        print(f"RESTORED AdrenoMetal baseline ({addon.stat().st_size} B, trust {trust.stat().st_size} B)")
        return

    bundle = args.bundle.resolve()
    nm_bin = bundle / "NativeAdrenoMetal"
    nm_info = bundle / "Info.plist"
    nm_cr = bundle / "_CodeSignature/CodeResources"
    for p in (nm_bin, nm_info, nm_cr):
        if not p.is_file():
            raise FileNotFoundError(f"Missing {p}")

    nm_raw = nm_bin.read_bytes()
    cdhash = ria.macho_cdhash_sha256(nm_raw)

    drop_rels = {
        "addons/NativeAdrenoMetal.bundle/libvulkan_freedreno.dylib",
        "addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal",
        "addons/NativeAdrenoMetal.bundle/Info.plist",
        "addons/NativeAdrenoMetal.bundle/_CodeSignature/CodeResources",
        "addons/NativeAdrenoMetal.bundle/air-cache.nmpack",
    }
    base_entries = ria.read_ngpuadd2(addon_bak)
    new_entries = [(rel, mode, raw) for rel, mode, raw in base_entries if rel not in drop_rels]
    new_entries.extend([
        ("addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal", 0o755, nm_raw),
        ("addons/NativeAdrenoMetal.bundle/Info.plist", 0o644, nm_info.read_bytes()),
        ("addons/NativeAdrenoMetal.bundle/_CodeSignature/CodeResources", 0o644, nm_cr.read_bytes()),
    ])
    nm_pack = bundle / "air-cache.nmpack"
    if nm_pack.is_file():
        new_entries.append(("addons/NativeAdrenoMetal.bundle/air-cache.nmpack", 0o644, nm_pack.read_bytes()))

    rels = [r for r, _m, _raw in new_entries]
    if len(rels) != len(set(rels)):
        raise RuntimeError("Duplicate entry detected in NGPUADD2 repack")

    ria.write_ngpuadd2(addon, new_entries)
    new_mod = ria.build_tc_v2_module([cdhash])
    ria.append_trust_bundle(trust_bak, trust, new_mod)

    print(
        f"SWAPPED zero-Vulkan NativeMetal A650: entries={len(base_entries)}->{len(new_entries)} "
        f"addon={addon.stat().st_size} B trust={trust.stat().st_size} B "
        f"4K_cdhash={cdhash.hex()}"
    )


if __name__ == "__main__":
    main()
