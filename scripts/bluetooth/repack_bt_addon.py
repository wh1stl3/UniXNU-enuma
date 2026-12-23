#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Idempotently repack NativeMetal gpuaddon (NGPUADD2) and owner-trust bundle with QCA6390 BT stack.

Removes the hijacked daemons/com.apple.bluetoothd.plist, installs:
  - bt-sbin/bluetoothd               (0o755)
  - bt-sbin/BlueTool                 (0o755)
  - appsync-lib/QcaBTType0.dylib     (0o755)
  - daemons/com.apple.BlueTool.plist (0o644)
and appends the 3 verified 4K CDHashes from out/bt-staging/trust-bt.json as a
deterministic v2 trustcache module in owner-trust-nativemetal.bundle.
"""
import argparse
import hashlib
import json
import shutil
import struct
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
sys.path.insert(0, str(REPO_ROOT / "scripts/icloud"))
import repack_icloud_addon as ria  # noqa: E402

FW_DIR = REPO_ROOT / ".cache/firmware/adreno"
DEFAULT_STAGING = REPO_ROOT / "out/bt-staging"
BT_TC_UUID_SEED = b"enuma-bt-qca6390-v2-tc:"


def resolve_path(base_dir: Path, raw: str) -> Path:
    p = Path(raw)
    if p.is_absolute() or p.parent != Path("."):
        return p.resolve()
    return (base_dir / p).resolve()


def build_bt_tc_v2_module(cdhashes: list[bytes]) -> tuple[bytes, bytes]:
    unique = sorted(set(cdhashes))
    uuid = hashlib.sha256(BT_TC_UUID_SEED + b"".join(unique)).digest()[:16]
    hdr = struct.pack("<I16sI", 2, uuid, len(unique))
    entries = b"".join(h + struct.pack("<BBBB", 2, 0, 0, 0) for h in unique)
    return uuid, hdr + entries


def upsert_trust_bundle(src_bundle: Path, dst_bundle: Path, mod_uuid: bytes, new_module: bytes) -> tuple[int, int]:
    """Append new_module idempotently, replacing any prior module with the same UUID."""
    raw = src_bundle.read_bytes()
    n = struct.unpack_from("<I", raw, 0)[0]
    offs = list(struct.unpack_from(f"<{n}I", raw, 4))
    modules = []
    for i, off in enumerate(offs):
        end = offs[i + 1] if i + 1 < n else len(raw)
        mod = raw[off:end]
        if len(mod) >= 20 and mod[4:20] == mod_uuid:
            continue
        modules.append(mod)
    before = len(modules)
    modules.append(new_module)
    new_n = len(modules)
    hdr_len = 4 + 4 * new_n
    new_offs = []
    cur = hdr_len
    for m in modules:
        new_offs.append(cur)
        cur += len(m)
    out_hdr = struct.pack(f"<I{new_n}I", new_n, *new_offs)
    dst_bundle.write_bytes(out_hdr + b"".join(modules))
    return before, new_n


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--staging-dir", type=Path, default=DEFAULT_STAGING,
                    help="Directory containing staged bluetoothd, BlueTool, QcaBTType0.dylib, plist, trust-bt.json")
    ap.add_argument("--trust-json", type=Path, default=None,
                    help="Override path to trust-bt.json (default: <staging-dir>/trust-bt.json)")
    ap.add_argument("--firmware-dir", type=Path, default=FW_DIR,
                    help="Base firmware directory for relative addon/trust filenames")
    ap.add_argument("--base-addon", default="gpuaddon-nativemetal.bin.pre-bt.bak",
                    help="Input NGPUADD2 addon (filename in --firmware-dir or explicit path)")
    ap.add_argument("--out-addon", default="gpuaddon-nativemetal.bin",
                    help="Output NGPUADD2 addon (filename in --firmware-dir or explicit path)")
    ap.add_argument("--base-trust", default="owner-trust-nativemetal.bundle.pre-bt.bak",
                    help="Input trustcache bundle (filename in --firmware-dir or explicit path)")
    ap.add_argument("--out-trust", default="owner-trust-nativemetal.bundle",
                    help="Output trustcache bundle (filename in --firmware-dir or explicit path)")
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    staging = args.staging_dir.resolve()
    trust_json_path = (args.trust_json or (staging / "trust-bt.json")).resolve()

    if not trust_json_path.is_file():
        raise FileNotFoundError(f"Missing BT trust metadata: {trust_json_path}")

    trust_meta = json.loads(trust_json_path.read_text(encoding="utf-8"))

    base_addon = resolve_path(fw, args.base_addon)
    out_addon = resolve_path(fw, args.out_addon)
    base_trust = resolve_path(fw, args.base_trust)
    out_trust = resolve_path(fw, args.out_trust)

    if not base_addon.is_file():
        if out_addon.is_file():
            shutil.copyfile(out_addon, base_addon)
        else:
            raise FileNotFoundError(f"Missing base addon: {base_addon}")
    if not base_trust.is_file():
        if out_trust.is_file():
            shutil.copyfile(out_trust, base_trust)
        else:
            raise FileNotFoundError(f"Missing base trust bundle: {base_trust}")

    add_specs = [
        ("bt-sbin/bluetoothd", 0o755, staging / "bluetoothd", "bluetoothd"),
        ("bt-sbin/BlueTool", 0o755, staging / "BlueTool", "BlueTool"),
        ("appsync-lib/QcaBTType0.dylib", 0o755, staging / "QcaBTType0.dylib", "QcaBTType0.dylib"),
        ("daemons/com.apple.BlueTool.plist", 0o644, staging / "com.apple.BlueTool.plist", None),
    ]

    cdhashes: list[bytes] = []
    staged_payloads: list[tuple[str, int, bytes]] = []
    for rel, mode, src, trust_key in add_specs:
        if not src.is_file():
            raise FileNotFoundError(f"Missing staged BT artifact: {src}")
        raw = src.read_bytes()
        if trust_key is not None:
            meta = trust_meta.get(trust_key)
            if not isinstance(meta, dict) or "cdhash_4k" not in meta:
                raise KeyError(f"trust-bt.json missing cdhash_4k for {trust_key}")
            expected_hex = meta["cdhash_4k"].lower()
            actual_cdh = ria.macho_cdhash_sha256(raw)
            if actual_cdh.hex() != expected_hex:
                raise ValueError(
                    f"4K CDHash mismatch for {trust_key}: "
                    f"Mach-O={actual_cdh.hex()} != trust-bt.json={expected_hex}"
                )
            cdhashes.append(bytes.fromhex(expected_hex))
            print(f"  + {rel} ({len(raw)} bytes, 4K cdhash={expected_hex})")
        else:
            print(f"  + {rel} ({len(raw)} bytes)")
        staged_payloads.append((rel, mode, raw))

    if len(cdhashes) != 3:
        raise ValueError(f"Expected 3 BT 4K CDHashes, got {len(cdhashes)}")

    entries_raw = ria.read_ngpuadd2(base_addon)
    drop_rels = {
        "daemons/com.apple.bluetoothd.plist",
        *(rel for rel, _mode, _raw in staged_payloads),
    }
    removed_hijack = any(rel == "daemons/com.apple.bluetoothd.plist" for rel, _m, _r in entries_raw)
    new_entries = [(rel, mode, raw) for rel, mode, raw in entries_raw if rel not in drop_rels]
    new_entries.extend(staged_payloads)

    ria.write_ngpuadd2(out_addon, new_entries)
    mod_uuid, tc_mod = build_bt_tc_v2_module(cdhashes)
    before_mods, after_mods = upsert_trust_bundle(base_trust, out_trust, mod_uuid, tc_mod)

    print(
        f"REPACKED BT addon {base_addon.name} -> {out_addon.name}: "
        f"entries={len(entries_raw)}->{len(new_entries)} "
        f"removed_hijacked_btd_plist={removed_hijack} "
        f"addon={out_addon.stat().st_size} B"
    )
    print(
        f"UPDATED  BT trust {base_trust.name} -> {out_trust.name}: "
        f"modules={before_mods}->{after_mods} (+{len(cdhashes)} 4K CDHashes, "
        f"uuid={mod_uuid.hex()}, {out_trust.stat().st_size} B)"
    )


if __name__ == "__main__":
    main()
