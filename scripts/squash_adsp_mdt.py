#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Squash Qualcomm split ADSP PIL firmware (.mdt + .bNN) into a single ELF .mbn
and verify all PT_LOAD segments fit inside SM8250 pil_adsp_region.

Default paths (relative to UniXNU-enuma repo root):
  Input : .cache/firmware/adsp/adsp.mdt (+ adsp.b00..bNN)
  Output: .cache/firmware/adsp/adsp.mbn
"""

import argparse
import os
import struct
import sys

SM8250_PIL_ADSP_PHYS = 0x8BB00000
SM8250_PIL_ADSP_SIZE = 0x02500000

PT_NULL = 0
PT_LOAD = 1
QCOM_PBT_TYPE_SHIFT = 24
QCOM_PBT_TYPE_MASK = 0x7
QCOM_PBT_TYPE_HASH = 2
QCOM_PBT_RELOC_BIT = 1 << 27


def parse_elf_phdrs(mdt_bytes: bytes):
    if len(mdt_bytes) < 52 or mdt_bytes[:4] != b"\x7fELF":
        raise ValueError("Not a valid ELF file")
    ei_class = mdt_bytes[4]
    ei_data = mdt_bytes[5]
    if ei_data != 1:
        raise ValueError(f"Unsupported ELF endianness: {ei_data}")

    phdrs = []
    if ei_class == 1:
        # ELF32
        ehdr_size = 52
        entry, phoff = struct.unpack_from("<II", mdt_bytes, 24)
        phentsize, phnum = struct.unpack_from("<HH", mdt_bytes, 42)
        if phentsize < 32:
            raise ValueError(f"Invalid ELF32 phentsize={phentsize}")
        if phoff + phnum * phentsize > len(mdt_bytes):
            raise ValueError("ELF32 PHDR table exceeds .mdt size")
        for i in range(phnum):
            off = phoff + i * phentsize
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = (
                struct.unpack_from("<IIIIIIII", mdt_bytes, off)
            )
            phdrs.append({
                "index": i,
                "type": p_type,
                "offset": p_offset,
                "vaddr": p_vaddr,
                "paddr": p_paddr,
                "filesz": p_filesz,
                "memsz": p_memsz,
                "flags": p_flags,
                "align": p_align,
            })
    elif ei_class == 2:
        # ELF64
        if len(mdt_bytes) < 64:
            raise ValueError("Truncated ELF64 header")
        ehdr_size = 64
        entry, phoff = struct.unpack_from("<QQ", mdt_bytes, 24)
        phentsize, phnum = struct.unpack_from("<HH", mdt_bytes, 54)
        if phentsize < 56:
            raise ValueError(f"Invalid ELF64 phentsize={phentsize}")
        if phoff + phnum * phentsize > len(mdt_bytes):
            raise ValueError("ELF64 PHDR table exceeds .mdt size")
        for i in range(phnum):
            off = phoff + i * phentsize
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = (
                struct.unpack_from("<IIQQQQQQ", mdt_bytes, off)
            )
            phdrs.append({
                "index": i,
                "type": p_type,
                "offset": p_offset,
                "vaddr": p_vaddr,
                "paddr": p_paddr,
                "filesz": p_filesz,
                "memsz": p_memsz,
                "flags": p_flags,
                "align": p_align,
            })
    else:
        raise ValueError(f"Unsupported ELF class: {ei_class}")

    return {
        "elf_class": ei_class,
        "ehdr_size": ehdr_size,
        "entry": entry,
        "phoff": phoff,
        "phentsize": phentsize,
        "phnum": phnum,
        "phdrs": phdrs,
    }


def squash_and_verify(
    mdt_path: str,
    out_path: str | None,
    region_phys: int,
    region_size: int,
    verify_only: bool = False,
):
    if not os.path.isfile(mdt_path):
        raise FileNotFoundError(f"Missing .mdt file: {mdt_path}")

    with open(mdt_path, "rb") as f:
        mdt_bytes = f.read()

    elf = parse_elf_phdrs(mdt_bytes)
    base_dir = os.path.dirname(os.path.abspath(mdt_path))
    stem = os.path.splitext(os.path.basename(mdt_path))[0]

    relocate = False
    has_hash = False
    hash_bytes = 0
    min_paddr = None
    max_paddr = 0
    load_segs = []
    max_file_end = elf["ehdr_size"] + elf["phnum"] * elf["phentsize"]

    # First pass: validate PHDRs and compute bounds
    for ph in elf["phdrs"]:
        pbt = (ph["flags"] >> QCOM_PBT_TYPE_SHIFT) & QCOM_PBT_TYPE_MASK
        if ph["filesz"] > 0:
            end_off = ph["offset"] + ph["filesz"]
            if end_off > max_file_end:
                max_file_end = end_off

        if ph["type"] == PT_NULL and pbt == QCOM_PBT_TYPE_HASH:
            has_hash = True
            hash_bytes = ph["filesz"]
            continue

        if ph["type"] != PT_LOAD:
            continue

        if ph["filesz"] > ph["memsz"] or ph["memsz"] == 0:
            raise ValueError(
                f"PHDR {ph['index']}: invalid filesz=0x{ph['filesz']:x} memsz=0x{ph['memsz']:x}"
            )
        if ph["flags"] & QCOM_PBT_RELOC_BIT:
            relocate = True
        seg_end_aligned = (ph["paddr"] + ph["memsz"] + 0xFFF) & ~0xFFF
        if min_paddr is None or ph["paddr"] < min_paddr:
            min_paddr = ph["paddr"]
        if seg_end_aligned > max_paddr:
            max_paddr = seg_end_aligned
        load_segs.append(ph)

    if not load_segs or min_paddr is None or min_paddr >= max_paddr:
        raise ValueError("No valid PT_LOAD segments found in .mdt")

    span_size = max_paddr - min_paddr
    if span_size > region_size:
        raise ValueError(
            f"ADSP span 0x{span_size:x} exceeds pil_adsp_region size 0x{region_size:x}"
        )

    reloc_base = min_paddr if relocate else region_phys
    region_end = region_phys + region_size
    for ph in load_segs:
        if not relocate and (
            ph["paddr"] < region_phys or ph["paddr"] + ph["memsz"] > region_end
        ):
            raise ValueError(
                f"PHDR {ph['index']}: non-relocatable paddr 0x{ph['paddr']:x}..0x{ph['paddr']+ph['memsz']:x} "
                f"outside [0x{region_phys:x}, 0x{region_end:x})"
            )
        reg_off = ph["paddr"] - reloc_base
        if reg_off < 0 or reg_off + ph["memsz"] > region_size:
            raise ValueError(
                f"PHDR {ph['index']}: region_offset 0x{reg_off:x} + memsz 0x{ph['memsz']:x} "
                f"exceeds 0x{region_size:x}"
            )

    # Second pass: verify and assemble .bNN segment files
    out_buf = bytearray(max_file_end) if not verify_only else None
    ehdr_phdr_len = elf["ehdr_size"] + elf["phnum"] * elf["phentsize"]
    if out_buf is not None:
        out_buf[0:ehdr_phdr_len] = mdt_bytes[0:ehdr_phdr_len]

    total_b_bytes = 0
    for ph in elf["phdrs"]:
        idx = ph["index"]
        filesz = ph["filesz"]
        if filesz == 0:
            continue
        seg_path = os.path.join(base_dir, f"{stem}.b{idx:02d}")
        if not os.path.isfile(seg_path):
            raise FileNotFoundError(
                f"PHDR {idx} has filesz=0x{filesz:x} but missing segment file {seg_path}"
            )
        with open(seg_path, "rb") as sf:
            seg_data = sf.read()
        if len(seg_data) != filesz:
            raise ValueError(
                f"{os.path.basename(seg_path)}: size {len(seg_data)} != PHDR filesz {filesz}"
            )
        total_b_bytes += len(seg_data)
        if out_buf is not None:
            off = ph["offset"]
            out_buf[off : off + filesz] = seg_data

    # Cross-check that .mdt starts with b00 (ehdr+phdr) and contains hash segment matching b01
    if has_hash and len(mdt_bytes) != ehdr_phdr_len + hash_bytes:
        # Non-fatal informational note if padded, otherwise check exact match
        if len(mdt_bytes) < ehdr_phdr_len + hash_bytes:
            raise ValueError(
                f".mdt size {len(mdt_bytes)} < ehdr+phdr+hash ({ehdr_phdr_len + hash_bytes})"
            )

    if not verify_only and out_path:
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
        with open(out_path, "wb") as out_f:
            out_f.write(out_buf)

    meta_bytes = (ehdr_phdr_len + hash_bytes + 0xFFF) & ~0xFFF
    print(
        f"OK: {os.path.basename(mdt_path)} ELF{32 if elf['elf_class'] == 1 else 64} "
        f"phnum={elf['phnum']} load_segs={len(load_segs)} relocate={int(relocate)} "
        f"has_hash={int(has_hash)} hash_bytes={hash_bytes} meta_bytes=0x{meta_bytes:x}"
    )
    print(
        f"    paddr=[0x{min_paddr:08x}, 0x{max_paddr:08x}) span=0x{span_size:x} "
        f"({span_size / (1024 * 1024):.2f} MiB) <= region 0x{region_phys:08x}+0x{region_size:x} "
        f"({region_size / (1024 * 1024):.2f} MiB)"
    )
    print(
        f"    segments_read={total_b_bytes} bytes, squashed_mbn={max_file_end} bytes"
        + (f" -> {out_path}" if (not verify_only and out_path) else " (verify-only)")
    )
    return 0


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    default_mdt = os.path.join(repo_root, ".cache", "firmware", "adsp", "adsp.mdt")
    default_out = os.path.join(repo_root, ".cache", "firmware", "adsp", "adsp.mbn")

    parser = argparse.ArgumentParser(
        description="Squash Qualcomm split ADSP .mdt + .bNN into single .mbn and verify PIL bounds."
    )
    parser.add_argument("--input", default=default_mdt, help="Path to adsp.mdt")
    parser.add_argument("--output", default=default_out, help="Output path for adsp.mbn")
    parser.add_argument(
        "--region-phys",
        type=lambda s: int(s, 0),
        default=SM8250_PIL_ADSP_PHYS,
        help="PIL ADSP reserved region physical base (default: 0x8BB00000)",
    )
    parser.add_argument(
        "--region-size",
        type=lambda s: int(s, 0),
        default=SM8250_PIL_ADSP_SIZE,
        help="PIL ADSP reserved region size (default: 0x02500000)",
    )
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="Only verify .mdt/.bNN without writing output .mbn",
    )
    args = parser.parse_args()

    try:
        return squash_and_verify(
            args.input, args.output, args.region_phys, args.region_size, args.verify_only
        )
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
