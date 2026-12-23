#!/usr/bin/env python3
"""Layer enuma_flashlight_shim.dylib (+ SpringBoard/locationd DYLD_INSERT_LIBRARIES) onto NativeMetal addon."""
import argparse
import plistlib
import shutil
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
sys.path.insert(0, str(REPO_ROOT / "scripts/icloud"))
sys.path.insert(0, str(REPO_ROOT / "scripts/appsync"))
import repack_icloud_addon as ria  # noqa: E402
import sign_launchd_plist  # noqa: E402

FW_DIR = REPO_ROOT / ".cache/firmware/adreno"
DEFAULT_SHIM = REPO_ROOT / "out/torch-staging/enuma_flashlight_shim.dylib"


def inject_dyld_insert(ld: dict, key: str, dylib_path: str) -> None:
    job = ld.get(key)
    if not isinstance(job, dict):
        raise KeyError(f"launchd.plist missing {key}")
    env = dict(job.get("EnvironmentVariables") or {})
    cur = env.get("DYLD_INSERT_LIBRARIES", "")
    parts = [p for p in cur.split(":") if p]
    if dylib_path not in parts:
        parts.append(dylib_path)
    env["DYLD_INSERT_LIBRARIES"] = ":".join(parts)
    job["EnvironmentVariables"] = env


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--shim", type=Path, default=DEFAULT_SHIM)
    ap.add_argument("--firmware-dir", type=Path, default=FW_DIR)
    ap.add_argument("--base-addon", default="gpuaddon-nativemetal.bin.v88.bak")
    ap.add_argument("--base-trust", default="owner-trust-nativemetal.bundle.v88.bak")
    ap.add_argument("--out-addon", default="gpuaddon-nativemetal.bin")
    ap.add_argument("--out-trust", default="owner-trust-nativemetal.bundle")
    ap.add_argument("--drop-locationd", action="store_true", default=True)
    ap.add_argument("--keep-locationd", action="store_false", dest="drop_locationd")
    ap.add_argument("--drop-flashlight-shim", action="store_true", default=False)
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    shim_p = args.shim.resolve()
    if not args.drop_flashlight_shim and not shim_p.is_file():
        raise FileNotFoundError(f"Missing flashlight shim: {shim_p}")

    base_addon = fw / args.base_addon
    base_trust = fw / args.base_trust
    out_addon = fw / args.out_addon
    out_trust = fw / args.out_trust
    if not base_addon.is_file():
        shutil.copyfile(out_addon, base_addon)
    if not base_trust.is_file():
        shutil.copyfile(out_trust, base_trust)

    shim_raw = None if args.drop_flashlight_shim else shim_p.read_bytes()
    shim_cd = None if shim_raw is None else ria.macho_cdhash_sha256(shim_raw)

    entries_raw = ria.read_ngpuadd2(base_addon)
    entries_map = {rel: (mode, raw) for rel, mode, raw in entries_raw}
    launchd_raw = entries_map["xpc/launchd.plist"][1]
    is_bplist = launchd_raw[:6] == b"bplist"
    launchd_obj = plistlib.loads(launchd_raw)
    ld = launchd_obj["LaunchDaemons"]

    if not args.drop_flashlight_shim:
        inject_dyld_insert(ld, "/System/Library/LaunchDaemons/com.apple.SpringBoard.plist",
                           "/usr/lib/enuma_flashlight_shim.dylib")
    if args.drop_locationd:
        inject_dyld_insert(ld, "/System/Library/LaunchDaemons/com.apple.locationd.plist",
                           "/usr/lib/enuma_locationd_shim.dylib")

    new_launchd_raw = plistlib.dumps(
        launchd_obj,
        fmt=plistlib.FMT_BINARY if is_bplist else plistlib.FMT_XML,
        sort_keys=False,
    )
    new_launchd_sig = sign_launchd_plist.build_detached_sig(new_launchd_raw)
    sig_cd = ria.cdhash_from_superblob(new_launchd_sig)

    drop_rels = {
        "appsync-lib/enuma_flashlight_shim.dylib",
        "xpc/launchd.plist",
        "xpc/launchd.plist.sig",
    }
    if args.drop_locationd:
        drop_rels.add("wifi-bin/locationd")

    new_entries = [(rel, mode, raw) for rel, mode, raw in entries_raw if rel not in drop_rels]
    if shim_raw is not None:
        new_entries.append(("appsync-lib/enuma_flashlight_shim.dylib", 0o755, shim_raw))
    new_entries.extend([
        ("xpc/launchd.plist", 0o644, new_launchd_raw),
        ("xpc/launchd.plist.sig", 0o644, new_launchd_sig),
    ])

    ria.write_ngpuadd2(out_addon, new_entries)
    cds = [sig_cd] if shim_cd is None else [shim_cd, sig_cd]
    mod = ria.build_tc_v2_module(cds)
    ria.append_trust_bundle(base_trust, out_trust, mod)

    print(
        f"PACKED {'clean (no torch shim)' if shim_raw is None else 'torch shim'} onto {base_addon.name} -> {out_addon.name}: "
        f"entries={len(entries_raw)}->{len(new_entries)} "
        f"addon={out_addon.stat().st_size} B (saved {base_addon.stat().st_size - out_addon.stat().st_size} B) "
        f"trust={out_trust.stat().st_size} B "
        f"drop_loc={args.drop_locationd} drop_fb_shim={args.drop_flashlight_shim} "
        f"sig_cd={sig_cd.hex()}"
    )


if __name__ == "__main__":
    main()
