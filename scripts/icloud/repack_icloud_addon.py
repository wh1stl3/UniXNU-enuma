#!/usr/bin/env python3
"""Idempotently repack gpuaddon.bin (NGPUADD2) and owner-trust.bundle with Stage 1A iCloud/APNs binaries."""
import argparse
import hashlib
from pathlib import Path
import plistlib
import shutil
import struct
import sys
import zlib


SCRIPT_DIR = Path(__file__).resolve().parent
APPSYNC_DIR = SCRIPT_DIR.parent / "appsync"
FIRMWARE_DIR = SCRIPT_DIR.parents[1] / ".cache/firmware/adreno"

sys.path.insert(0, str(APPSYNC_DIR))
import sign_launchd_plist  # noqa: E402


def read_ngpuadd2(path: Path):
    data = path.read_bytes()
    magic, count, zero, total = struct.unpack_from("<8sIIQ", data, 0)
    if magic != b"NGPUADD2" or zero != 0 or total != len(data):
        raise ValueError(f"Invalid NGPUADD2 header in {path}")
    entries = []
    off = 24
    for _ in range(count):
        plen, mode, raw_sz, comp_sz = struct.unpack_from("<IIQQ", data, off)
        off += 24
        rel = data[off : off + plen].rstrip(b"\x00").decode("utf-8")
        off = (off + plen + 7) & ~7
        payload = data[off : off + comp_sz]
        off = (off + comp_sz + 7) & ~7
        raw = payload if comp_sz == raw_sz else zlib.decompress(payload)
        if len(raw) != raw_sz:
            raise ValueError(f"Size mismatch for {rel}")
        entries.append((rel, mode, raw))
    return entries


def write_ngpuadd2(path: Path, entries):
    chunks = []
    for rel, mode, raw in entries:
        rel_b = rel.encode("utf-8") + b"\x00"
        comp = zlib.compress(raw, 6)
        payload = comp if len(comp) < len(raw) else raw
        hdr = struct.pack("<IIQQ", len(rel_b), mode, len(raw), len(payload))
        rec = hdr + rel_b + b"\x00" * ((-len(rel_b)) & 7) + payload + b"\x00" * ((-len(payload)) & 7)
        chunks.append(rec)
    body = b"".join(chunks)
    total = 24 + len(body)
    header = struct.pack("<8sIIQ", b"NGPUADD2", len(entries), 0, total)
    path.write_bytes(header + body)


def cdhash_from_superblob(blob: bytes) -> bytes:
    sb_magic, _sb_len, sb_cnt = struct.unpack_from(">3I", blob, 0)
    if sb_magic != 0xFADE0CC0:
        raise ValueError("Invalid SuperBlob magic")
    for i in range(sb_cnt):
        _slot, off = struct.unpack_from(">II", blob, 12 + i * 8)
        cd_magic, cd_len = struct.unpack_from(">II", blob, off)
        if cd_magic == 0xFADE0C02:
            hash_type = blob[off + 37]
            page_shift = blob[off + 39]
            if hash_type != 2:
                raise ValueError(f"Expected SHA256 CodeDirectory (hashType=2), got {hash_type}")
            if page_shift != 12:
                raise ValueError(f"Expected 4 KiB pageSize (2^12=4096), got 2^{page_shift}={1<<page_shift}")
            return hashlib.sha256(blob[off : off + cd_len]).digest()[:20]
    raise ValueError("No CodeDirectory found in LC_CODE_SIGNATURE")


def _macho_superblob(data: bytes) -> bytes:
    """Return the LC_CODE_SIGNATURE SuperBlob bytes from a thin 64-bit Mach-O."""
    magic, _cpu, _subtype, _kind, ncmds, _sizeofcmds = struct.unpack_from("<6I", data, 0)
    if magic != 0xFEEDFACF:
        raise ValueError("Not a 64-bit Mach-O")
    at = 32
    cs_off = cs_sz = 0
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, at)
        if cmd == 0x1D:  # LC_CODE_SIGNATURE
            cs_off, cs_sz = struct.unpack_from("<II", data, at + 8)
            break
        at += cmdsize
    if not cs_off:
        raise ValueError("Missing LC_CODE_SIGNATURE")
    return data[cs_off : cs_off + cs_sz]


def macho_cdhash_sha256(data: bytes) -> bytes:
    """Extract 20-byte SHA256 CDHash from a thin arm64 Mach-O's LC_CODE_SIGNATURE."""
    return cdhash_from_superblob(_macho_superblob(data))


def verify_ls_sync_entitlements(data: bytes) -> None:
    """Fail loudly unless LC_CODE_SIGNATURE embeds XML entitlements (0xFADE7171) with required CoreServices keys."""
    blob = _macho_superblob(data)
    sb_magic, _sb_len, sb_cnt = struct.unpack_from(">3I", blob, 0)
    if sb_magic != 0xFADE0CC0:
        raise ValueError("Invalid SuperBlob magic")
    required_keys = (
        b"com.apple.lsapplicationworkspace.rebuildappdatabases",
        b"com.apple.private.coreservices.canmaplsdatabase",
        b"com.apple.private.coreservices.canmodifydatabase",
    )
    for i in range(sb_cnt):
        _slot, off = struct.unpack_from(">II", blob, 12 + i * 8)
        ent_magic, ent_len = struct.unpack_from(">II", blob, off)
        if ent_magic == 0xFADE7171:
            if ent_len < 8 or off + ent_len > len(blob):
                raise ValueError("Truncated XML entitlements slot in enuma-ls-sync")
            ent_xml = blob[off + 8 : off + ent_len]
            for key in required_keys:
                if key not in ent_xml:
                    raise ValueError(
                        f"enuma-ls-sync entitlements slot (0xFADE7171) missing {key.decode('ascii')}"
                    )
            return
    raise ValueError("enuma-ls-sync LC_CODE_SIGNATURE missing XML entitlements slot (0xFADE7171)")


def build_tc_v2_module(cdhashes):
    unique = sorted(set(cdhashes))
    uuid = hashlib.sha256(b"enuma-icloud-stage1-tc:" + b"".join(unique)).digest()[:16]
    hdr = struct.pack("<I16sI", 2, uuid, len(unique))
    entries = b"".join(h + struct.pack("<BBBB", 2, 0, 0, 0) for h in unique)
    return hdr + entries


def append_trust_bundle(src_bundle: Path, dst_bundle: Path, new_module: bytes):
    raw = src_bundle.read_bytes()
    n = struct.unpack_from("<I", raw, 0)[0]
    offs = list(struct.unpack_from(f"<{n}I", raw, 4))
    modules = []
    for i, off in enumerate(offs):
        end = offs[i + 1] if i + 1 < n else len(raw)
        modules.append(raw[off:end])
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


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--icloud-out", type=Path, required=True)
    ap.add_argument("--stage2-out", type=Path, default=None)
    ap.add_argument("--firmware-dir", type=Path, default=FIRMWARE_DIR)
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    addon = fw / "gpuaddon.bin"
    addon_bak = fw / "gpuaddon.bin.pre-icloud.bak"
    trust = fw / "owner-trust.bundle"
    trust_bak = fw / "owner-trust.bundle.pre-icloud.bak"

    if not addon_bak.is_file():
        shutil.copyfile(addon, addon_bak)
    if not trust_bak.is_file():
        shutil.copyfile(trust, trust_bak)

    base_entries = read_ngpuadd2(addon_bak)
    out = args.icloud_out.resolve()
    plist_path = SCRIPT_DIR / "com.redwood.anisetted.plist"
    plist_raw = plist_path.read_bytes()
    plist_obj = plistlib.loads(plist_raw)

    add_specs = [
        ("appsync-lib/libredwood_store.dylib", 0o755, out / "lib/libredwood_store.dylib", True),
        ("wifi-bin/redwood_anisetted", 0o755, out / "bin/redwood_anisetted", True),
        ("daemons/com.redwood.anisetted.plist", 0o644, plist_path, False),
        ("icloud-pfw/ApplePushService.framework/apsd", 0o755, out / "daemons/apsd", True),
        ("icloud-pfw/AuthKit.framework/akd", 0o755, out / "daemons/akd", True),
        ("icloud-pfw/CoreCDP.framework/cdpd", 0o755, out / "daemons/cdpd", True),
        ("icloud-pfw/CloudKitDaemon.framework/Support/cloudd", 0o755, out / "daemons/cloudd", True),
        ("icloud-pfw/iCloudNotification.framework/ind", 0o755, out / "daemons/ind", True),
        ("icloud-pfw/FamilyCircle.framework/familycircled", 0o755, out / "daemons/familycircled", True),
        ("icloud-pfw/CloudServices.framework/Helpers/com.apple.sbd", 0o755, out / "daemons/com.apple.sbd", True),
        ("icloud-accounts/accountsd", 0o755, out / "daemons/accountsd", True),
        ("icloud-apps/Preferences.app/Preferences", 0o755, out / "daemons/Preferences", True),
    ]
    ls_sync_plist_obj = None
    if args.stage2_out is not None:
        s2 = args.stage2_out.resolve()
        stage2_specs = [
            ("appsync-lib/libunixnu-ldid.dylib", 0o755, s2 / "lib/libunixnu-ldid.dylib", True),
            ("appsync-lib/libredwood_fp.dylib", 0o755, s2 / "lib/libredwood_fp.dylib", True),
            ("wifi-bin/redwood_fpdec", 0o755, s2 / "bin/redwood_fpdec", True),
            ("wifi-bin/redwood_anisetted", 0o755, s2 / "bin/redwood_anisetted", True),
            ("wifi-bin/installd", 0o755, s2 / "daemons/installd", True),
            ("icloud-pfw/AppStoreDaemon.framework/Support/appstored", 0o755, s2 / "daemons/appstored", True),
            ("icloud-pfw/AppleMediaServices.framework/amsaccountsd", 0o755, s2 / "daemons/amsaccountsd", True),
            ("icloud-pfw/AppleMediaServicesUI.framework/amsengagementd", 0o755, s2 / "daemons/amsengagementd", True),
            ("icloud-pfw/iTunesStore.framework/Support/itunesstored", 0o755, s2 / "daemons/itunesstored", True),
            ("icloud-apps/AppStore.app/AppStore", 0o755, s2 / "daemons/AppStore", True),
        ]
        ls_sync_bin = s2 / "bin/enuma-ls-sync"
        if ls_sync_bin.is_file():
            verify_ls_sync_entitlements(ls_sync_bin.read_bytes())
            ls_sync_plist_path = SCRIPT_DIR / "org.unixnu.enuma-ls-sync.plist"
            ls_sync_plist_obj = plistlib.loads(ls_sync_plist_path.read_bytes())
            stage2_specs.extend([
                ("wifi-bin/enuma-ls-sync", 0o755, ls_sync_bin, True),
                ("daemons/org.unixnu.enuma-ls-sync.plist", 0o644, ls_sync_plist_path, False),
            ])
        s2_rels = {r for r, _m, _p, _im in stage2_specs}
        add_specs = [x for x in add_specs if x[0] not in s2_rels] + stage2_specs

    # Inject com.redwood.anisetted (and org.unixnu.enuma-ls-sync when built) into existing xpc/launchd.plist and re-sign 4K
    # Also strip removed standalone sideloading daemon entry (org.unixnu.ipainstaller-setup.plist)
    launchd_raw = next((raw for rel, _m, raw in base_entries if rel == "xpc/launchd.plist"), None)
    if launchd_raw is None:
        raise RuntimeError("Missing xpc/launchd.plist in base gpuaddon.bin")
    is_bplist = launchd_raw.startswith(b"bplist")
    launchd_obj = plistlib.loads(launchd_raw)
    lds = launchd_obj.setdefault("LaunchDaemons", {})
    lds.pop("/System/Library/LaunchDaemons/org.unixnu.ipainstaller-setup.plist", None)
    lds["/System/Library/LaunchDaemons/com.redwood.anisetted.plist"] = plist_obj
    if ls_sync_plist_obj is not None:
        lds["/System/Library/LaunchDaemons/org.unixnu.enuma-ls-sync.plist"] = ls_sync_plist_obj
    else:
        lds.pop("/System/Library/LaunchDaemons/org.unixnu.enuma-ls-sync.plist", None)
    new_launchd_raw = plistlib.dumps(
        launchd_obj,
        fmt=plistlib.FMT_BINARY if is_bplist else plistlib.FMT_XML,
        sort_keys=False,
    )
    new_launchd_sig = sign_launchd_plist.build_detached_sig(new_launchd_raw)

    cdhashes = [cdhash_from_superblob(new_launchd_sig)]
    print(f"  * xpc/launchd.plist (+sig 4K cdhash={cdhashes[0].hex()})")

    drop_rels = {
        "wifi-bin/unixnu-appinst",
        "appsync-ipa/IPAInstaller.ipa",
        "daemons/org.unixnu.ipainstaller-setup.plist",
    }
    if ls_sync_plist_obj is None:
        drop_rels.update({
            "wifi-bin/enuma-ls-sync",
            "daemons/org.unixnu.enuma-ls-sync.plist",
        })
    def _is_dropped_sideload(rel: str) -> bool:
        return rel in drop_rels or rel.startswith("appsync-appdir/IPAInstaller.app/")

    replace_map = {
        "xpc/launchd.plist": (0o644, new_launchd_raw),
        "xpc/launchd.plist.sig": (0o644, new_launchd_sig),
    }
    add_rels = {rel for rel, _m, _s, _im in add_specs}
    new_entries = [
        (rel, replace_map[rel][0], replace_map[rel][1]) if rel in replace_map else (rel, mode, raw)
        for rel, mode, raw in base_entries
        if rel not in add_rels and not _is_dropped_sideload(rel)
    ]

    for rel, mode, src, is_macho in add_specs:
        raw = src.read_bytes()
        if is_macho:
            cdh = macho_cdhash_sha256(raw)
            cdhashes.append(cdh)
            print(f"  + {rel} ({len(raw)} bytes, 4K cdhash={cdh.hex()})")
        else:
            print(f"  + {rel} ({len(raw)} bytes)")
        new_entries.append((rel, mode, raw))

    write_ngpuadd2(addon, new_entries)
    tc_mod = build_tc_v2_module(cdhashes)
    append_trust_bundle(trust_bak, trust, tc_mod)
    print(f"Repacked {addon} ({len(base_entries)} -> {len(new_entries)} entries, {addon.stat().st_size} bytes)")
    print(f"Updated  {trust} (+{len(cdhashes)} 4K CDHashes, {trust.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
