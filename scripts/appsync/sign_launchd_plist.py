#!/usr/bin/env python3
"""Create a 4 KiB ad-hoc detached SuperBlob signature matching 21H461 xpc/launchd.plist.sig."""
import argparse
import hashlib
from pathlib import Path
import struct


IDENT = b"org.unixnu.wifi.launchd-cache\x00"
REQ_BLOB = struct.pack(">III", 0xFADE0C01, 12, 0)
CMS_BLOB = struct.pack(">II", 0xFADE0B01, 8)


def build_detached_sig(data: bytes) -> bytes:
    code_limit = len(data)
    page_size = 4096
    n_code = (code_limit + page_size - 1) // page_size
    n_spec = 2
    ident_off = 88
    hash_off = ident_off + len(IDENT) + n_spec * 32
    cd_len = hash_off + n_code * 32

    cd_hdr = struct.pack(
        ">9I4B4I4Q",
        0xFADE0C02,  # magic
        cd_len,      # length
        0x20400,     # version
        0x2,         # flags (ad-hoc)
        hash_off,    # hashOffset
        ident_off,   # identOffset
        n_spec,      # nSpecialSlots
        n_code,      # nCodeSlots
        code_limit,  # codeLimit
        32,          # hashSize
        2,           # hashType (SHA256)
        0,           # platform
        12,          # pageSize (2^12 = 4096)
        0,           # spare2
        0,           # scatterOffset
        0,           # teamOffset
        0,           # spare3
        0,           # codeLimit64
        0,           # execSegBase
        0,           # execSegLimit
        0,           # execSegFlags
    )
    assert len(cd_hdr) == 88

    spec_hashes = hashlib.sha256(REQ_BLOB).digest() + (b"\x00" * 32)
    code_hashes = b"".join(
        hashlib.sha256(data[i * page_size : (i + 1) * page_size]).digest()
        for i in range(n_code)
    )
    cd_blob = cd_hdr + IDENT + spec_hashes + code_hashes
    assert len(cd_blob) == cd_len

    sb_hdr_len = 12 + 3 * 8
    off_cd = sb_hdr_len
    off_req = off_cd + len(cd_blob)
    off_cms = off_req + len(REQ_BLOB)
    total_len = off_cms + len(CMS_BLOB)

    sb = (
        struct.pack(">III", 0xFADE0CC0, total_len, 3)
        + struct.pack(">II", 0x0, off_cd)
        + struct.pack(">II", 0x2, off_req)
        + struct.pack(">II", 0x10000, off_cms)
        + cd_blob
        + REQ_BLOB
        + CMS_BLOB
    )
    assert len(sb) == total_len
    return sb


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest-plist", type=Path, required=True)
    ap.add_argument("--selftest-sig", type=Path, required=True)
    ap.add_argument("--input", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    args = ap.parse_args()

    ref_sig = args.selftest_sig.read_bytes()
    test_sig = build_detached_sig(args.selftest_plist.read_bytes())
    if test_sig != ref_sig:
        raise SystemExit(
            f"Self-test FAILED: generated {len(test_sig)}B != reference {len(ref_sig)}B"
        )
    print(f"Self-test PASS: byte-exact match ({len(test_sig)} bytes, sha256={hashlib.sha256(test_sig).hexdigest()})")

    out_sig = build_detached_sig(args.input.read_bytes())
    args.output.write_bytes(out_sig)
    print(f"Signed {args.input} -> {args.output} ({len(out_sig)} bytes)")


if __name__ == "__main__":
    main()
