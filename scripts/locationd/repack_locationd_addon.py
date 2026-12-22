#!/usr/bin/env python3
"""Idempotently layer Stage C locationd + enuma_locationd_shim.dylib onto NGPUADD2 and trust bundle."""
import argparse
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
sys.path.insert(0, str(REPO_ROOT / "scripts/icloud"))
import repack_icloud_addon as ria  # noqa: E402

FW_DIR = REPO_ROOT / ".cache/firmware/adreno"
DEFAULT_STAGING = REPO_ROOT / "out/locationd-staging"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--staging", type=Path, default=DEFAULT_STAGING)
    ap.add_argument("--base-suffix", default="v84-adreno.bak")
    ap.add_argument("--out-suffix", default="v86-adreno.bak")
    ap.add_argument("--firmware-dir", type=Path, default=FW_DIR)
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    stg = args.staging.resolve()
    shim_p = stg / "enuma_locationd_shim.dylib"
    loc_p = stg / "locationd"
    if not shim_p.is_file() or not loc_p.is_file():
        raise FileNotFoundError(f"Missing locationd staging artifacts in {stg}")

    addon_bak = fw / f"gpuaddon.bin.{args.base_suffix}"
    trust_bak = fw / f"owner-trust.bundle.{args.base_suffix}"
    addon_out = fw / f"gpuaddon.bin.{args.out_suffix}"
    trust_out = fw / f"owner-trust.bundle.{args.out_suffix}"

    shim_raw = shim_p.read_bytes()
    loc_raw = loc_p.read_bytes()
    shim_cd = ria.macho_cdhash_sha256(shim_raw)
    loc_cd = ria.macho_cdhash_sha256(loc_raw)

    drop_rels = {"appsync-lib/enuma_locationd_shim.dylib", "wifi-bin/locationd"}
    entries = [(rel, mode, raw) for rel, mode, raw in ria.read_ngpuadd2(addon_bak) if rel not in drop_rels]
    entries.extend([
        ("appsync-lib/enuma_locationd_shim.dylib", 0o755, shim_raw),
        ("wifi-bin/locationd", 0o755, loc_raw),
    ])
    ria.write_ngpuadd2(addon_out, entries)

    mod = ria.build_tc_v2_module([shim_cd, loc_cd])
    ria.append_trust_bundle(trust_bak, trust_out, mod)

    print(
        f"PACKED locationd onto {addon_bak.name} -> {addon_out.name}: "
        f"entries={len(entries)} addon={addon_out.stat().st_size} B trust={trust_out.stat().st_size} B "
        f"shim_cd={shim_cd.hex()} loc_cd={loc_cd.hex()}"
    )


if __name__ == "__main__":
    main()
