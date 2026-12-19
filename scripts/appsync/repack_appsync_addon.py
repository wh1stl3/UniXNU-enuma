#!/usr/bin/env python3
"""Idempotently repack gpuaddon.bin (NGPUADD2) and owner-trust.bundle with AppSync + IPAInstaller.app."""
import argparse
import hashlib
from pathlib import Path
import shutil
import struct
import zlib


FIRMWARE_DIR = Path(__file__).resolve().parents[2] / ".cache/firmware/adreno"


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
    sb_magic, sb_len, sb_cnt = struct.unpack_from(">3I", blob, 0)
    if sb_magic != 0xFADE0CC0:
        raise ValueError("Invalid SuperBlob magic")
    for i in range(sb_cnt):
        slot, off = struct.unpack_from(">II", blob, 12 + i * 8)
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


def macho_cdhash_sha256(data: bytes) -> bytes:
    """Extract 20-byte SHA256 CDHash from a thin arm64 Mach-O's LC_CODE_SIGNATURE."""
    magic, cpu, subtype, kind, ncmds, sizeofcmds = struct.unpack_from("<6I", data, 0)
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
    return cdhash_from_superblob(data[cs_off : cs_off + cs_sz])


def build_tc_v2_module(cdhashes):
    unique = sorted(set(cdhashes))
    uuid = hashlib.sha256(b"enuma-appsync-tc:" + b"".join(unique)).digest()[:16]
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
    ap.add_argument("--appsync-out", type=Path, required=True)
    ap.add_argument("--firmware-dir", type=Path, default=FIRMWARE_DIR)
    args = ap.parse_args()

    fw = args.firmware_dir.resolve()
    addon = fw / "gpuaddon.bin"
    addon_bak = fw / "gpuaddon.bin.pre-appsync.bak"
    trust = fw / "owner-trust.bundle"
    trust_bak = fw / "owner-trust.bundle.pre-appsync.bak"

    if not addon_bak.is_file():
        shutil.copyfile(addon, addon_bak)
    if not trust_bak.is_file():
        shutil.copyfile(trust, trust_bak)

    base_entries = read_ngpuadd2(addon_bak)
    out = args.appsync_out.resolve()

    add_specs = [
        ("appsync-lib/UniXNUAppSync.dylib", 0o755, out / "lib/UniXNUAppSync.dylib", True),
        ("appsync-lib/libunixnu-ldid.dylib", 0o755, out / "lib/libunixnu-ldid.dylib", True),
        ("wifi-bin/installd", 0o755, out / "wifi-bin/installd", True),
        ("wifi-bin/unixnu-appinst", 0o755, out / "wifi-bin/unixnu-appinst", True),
        ("appsync-helper/com.apple.MobileInstallationHelperService", 0o755,
         out / "helper/com.apple.MobileInstallationHelperService", True),
        ("appsync-coreservices/SpringBoard.app/SpringBoard", 0o755,
         out / "coreservices/SpringBoard.app/SpringBoard", True),
        ("appsync-ipa/IPAInstaller.ipa", 0o644,
         out / "apps/IPAInstaller.ipa", False),
        ("appsync-appdir/IPAInstaller.app/IPAInstaller", 0o755,
         out / "apps/IPAInstaller.app/IPAInstaller", True),
        ("appsync-appdir/IPAInstaller.app/Info.plist", 0o644,
         out / "apps/IPAInstaller.app/Info.plist", False),
        ("appsync-appdir/IPAInstaller.app/PkgInfo", 0o644,
         out / "apps/IPAInstaller.app/PkgInfo", False),
        ("appsync-appdir/IPAInstaller.app/_CodeSignature/CodeResources", 0o644,
         out / "apps/IPAInstaller.app/_CodeSignature/CodeResources", False),
        ("daemons/org.unixnu.ipainstaller-setup.plist", 0o644,
         Path(__file__).resolve().parent / "org.unixnu.ipainstaller-setup.plist", False),
    ]

    for extra_rel, src_file in [
        ("appsync-helper/Info.plist", out / "helper/Info.plist"),
        ("appsync-helper/_CodeSignature/CodeResources", out / "helper/_CodeSignature/CodeResources"),
        ("appsync-coreservices/SpringBoard.app/_CodeSignature/CodeResources",
         out / "coreservices/SpringBoard.app/_CodeSignature/CodeResources"),
    ]:
        if src_file.is_file():
            add_specs.append((extra_rel, 0o644, src_file, False))

    xpc_plist = out / "xpc/launchd.plist"
    xpc_sig = out / "xpc/launchd.plist.sig"
    replace_map = {}
    cdhashes = []
    if xpc_plist.is_file() and xpc_sig.is_file():
        replace_map["xpc/launchd.plist"] = (0o644, xpc_plist.read_bytes())
        sig_raw = xpc_sig.read_bytes()
        replace_map["xpc/launchd.plist.sig"] = (0o644, sig_raw)
        cdh = cdhash_from_superblob(sig_raw)
        cdhashes.append(cdh)
        print(f"  * xpc/launchd.plist (+sig 4K cdhash={cdh.hex()})")

    new_entries = [
        (rel, replace_map[rel][0], replace_map[rel][1]) if rel in replace_map else (rel, mode, raw)
        for rel, mode, raw in base_entries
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
