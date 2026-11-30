#!/usr/bin/env python3
"""Independently check a saved TWRP GPT capture without device access."""
import argparse
import hashlib
import json
from pathlib import Path
import uuid

from store_placement_v1 import gpt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--receipt", required=True, help="full MAINT GPT SHA-256")
    args = parser.parse_args()
    if len(args.receipt) != 64 or any(c not in "0123456789abcdef" for c in args.receipt):
        parser.error("receipt must be a lowercase SHA-256")
    report = json.loads((args.capture / "report.json").read_text(encoding="utf-8"))
    segments = {}
    for name in ("primary-header", "primary-entries", "backup-header", "backup-entries"):
        metadata = report["segments"][name]
        data = (args.capture / (name + ".bin")).read_bytes()
        gpt.require(len(data) == metadata["bytes"] == metadata["blocks"] * gpt.BLOCK,
                    name + " length mismatch")
        gpt.require(hashlib.sha256(data).hexdigest() == metadata["sha256"],
                    name + " report hash mismatch")
        key = (metadata["lba"], metadata["blocks"])
        gpt.require(key not in segments, "duplicate segment extent")
        segments[key] = data
        print(f"{name}: LBA {key[0]}, {len(data)} bytes, report hash matches")
    geometry = report["geometry"]
    total = gpt.lu_blocks(geometry["last_lba"], geometry["block_bytes"])
    disk, user, digest = gpt.snapshot(lambda lba, count: segments[(lba, count)], total)
    gpt.require(digest.hex() == args.receipt == report["expected_gpt_sha256"] == report["gpt_sha256"],
                "GPT or receipt digest mismatch")
    gpt.require([user["start"], user["end"]] == geometry["userdata"],
                "GPT and capture geometry mismatch")
    header = gpt.header(segments[(1, 1)], 1, total)
    table = segments[(header["table"], header["blocks"])][:header["table_bytes"]]
    count = sum(any(table[offset:offset + 16]) for offset in range(0, len(table), 128))
    start, end = user["start"], user["end"]
    size = (end - start) * gpt.BLOCK
    print("GPT snapshot and MAINT receipt match; 4 segment hashes match capture report")
    print(f"disk GUID: {uuid.UUID(bytes=disk)}")
    print(f"disk blocks: {total}; bytes: {total * gpt.BLOCK}; partitions: {count}")
    print(f"userdata LBA: [{start}, {end}); byte range: [{start * gpt.BLOCK}, {end * gpt.BLOCK}); bytes: {size}")
    gpt.require(size == 0x38737FB000, "userdata differs from supplied fastboot size")
    print("userdata equals supplied fastboot size: True")


if __name__ == "__main__":
    main()
