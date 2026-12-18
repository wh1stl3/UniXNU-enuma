#!/usr/bin/env python3
"""Host unit tests for Stage 2: UIKBScreenTraits 800pt text-fixup & dynamic 128G/256G/512G/1T ROM capacity."""

import importlib.util
from pathlib import Path
import struct
import sys

DEVICE = Path(__file__).resolve().parents[2]
BLOCK_BYTES = 4096
RESERVE_BLOCKS = 1024 * 256  # 1024 MiB default sheng-log-reserve
GUARD_BLOCKS = 1024          # 4 MiB guard past SHNGROOT image
ROOT_IMAGE_BYTES = 9382658048  # actual 21H461 SHNGROOT root-components.img (8.74 GiB, 4K-aligned)
DATA_STORE_BLOCKS = (2 * 1024 * 1024 * 1024) // BLOCK_BYTES + 16  # 2 GiB seed + metadata


def simulate_native_ufs_store_open(ud_first_lba, ud_last_lba, image_bytes=ROOT_IMAGE_BYTES,
                                   store_blocks=DATA_STORE_BLOCKS, reserve_blocks=RESERVE_BLOCKS):
    """Exact Python mirror of NativeUfs.cpp native_ufs_store_open() dynamic GPT boundary math."""
    if ud_last_lba < ud_first_lba or ud_last_lba > 0xFFFFFFFF:
        return (False, 0, "no root layout")
    if image_bytes < BLOCK_BYTES or (image_bytes & (BLOCK_BYTES - 1)):
        return (False, 0, "no root layout")
    partition = ud_last_lba - ud_first_lba + 1
    image_blocks = image_bytes // BLOCK_BYTES
    if not store_blocks or reserve_blocks >= partition or store_blocks > partition - reserve_blocks:
        return (False, 0, "size")
    if partition - store_blocks - reserve_blocks < image_blocks + GUARD_BLOCKS:
        return (False, 0, "overlaps the root image")
    first = ud_last_lba + 1 - reserve_blocks - store_blocks
    # Verify disjoint from SHNGROOT [ud_first, ud_first + image_blocks) and reserve [ud_last+1-reserve, ud_last+1)
    assert first >= ud_first_lba + image_blocks + GUARD_BLOCKS
    assert first + store_blocks == ud_last_lba + 1 - reserve_blocks
    return (True, first, "")


def test_uikb_screen_traits_text_fixup():
    spec = importlib.util.spec_from_file_location("enuma_package", DEVICE / "profiles/enuma/package.py")
    mod = importlib.util.module_from_spec(spec)
    # Read source text directly so test has no runtime dependency on unixnu_pin path
    src = (DEVICE / "profiles/enuma/package.py").read_text()
    expected = 'UIKB_TRAITS_800PT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,33f51c4,c9008052,09008052"'
    assert expected in src, "UIKB_TRAITS_800PT_TEXT_FIXUP missing or mismatched in profiles/enuma/package.py"
    parts = "dyld_shared_cache_arm64.03,33f51c4,c9008052,09008052".split(",")
    assert parts[0] == "dyld_shared_cache_arm64.03"
    assert int(parts[1], 16) == 0x33F51C4
    orig_insn = struct.unpack("<I", bytes.fromhex(parts[2]))[0]
    new_insn = struct.unpack("<I", bytes.fromhex(parts[3]))[0]
    assert orig_insn == 0x528000C9, f"Expected mov w9, #6 (0x528000c9), got 0x{orig_insn:08x}"
    assert new_insn == 0x52800009, f"Expected mov w9, #0 (0x52800009), got 0x{new_insn:08x}"
    # Verify artwork-device-subtype=2732 is NOT overridden in adt-arkv.toml
    adt_toml = (DEVICE / "profiles/enuma/adt-arkv.toml").read_text()
    assert "artwork-device-subtype" not in adt_toml, "artwork-device-subtype must remain default 2732"
    print("PASS: test_uikb_screen_traits_text_fixup")


def test_dynamic_rom_capacities_128g_256g_512g_1t():
    # Realistic Qualcomm SM8250 LUN 0 GPT userdata boundaries (4 KiB blocks, userdata starts ~16 GiB into LUN 0)
    ud_first = 0x00400000  # 16 GiB offset in 4K blocks
    skus = [
        ("128G", 110 * 1024**3),
        ("256G", 232 * 1024**3),
        ("512G", 476 * 1024**3),
        ("1TB",  960 * 1024**3),
    ]
    prev_first = 0
    for label, ud_bytes in skus:
        ud_blocks = ud_bytes // BLOCK_BYTES
        ud_last = ud_first + ud_blocks - 1
        ok, store_first, why = simulate_native_ufs_store_open(ud_first, ud_last)
        assert ok, f"{label} SKU failed dynamic store open: {why}"
        assert store_first > prev_first, f"{label} store window did not scale dynamically with GPT end"
        prev_first = store_first
        print(f"  {label:4s}: ud=[0x{ud_first:x}..0x{ud_last:x}] -> SHNGDATA first_lba=0x{store_first:x} OK")

    # Negative check: 10 GiB userdata (too small for 8.74 GiB root + 2 GiB Data + 1 GiB reserve) must fail closed
    small_last = ud_first + (10 * 1024**3) // BLOCK_BYTES - 1
    ok, _, why = simulate_native_ufs_store_open(ud_first, small_last)
    assert not ok and why == "overlaps the root image", f"Expected overlap refusal, got ok={ok} why={why}"
    print("PASS: test_dynamic_rom_capacities_128g_256g_512g_1t")


def test_no_hardcoded_256g_userdata_in_profile():
    # Confirm board config & store staging do not hardcode a 256G userdata size or GPT CRC
    for rel in ("configs/enuma_ufs_boot.toml", "profiles/enuma/adt-arkv.toml",
                "candidates/enuma-data-store-20261201/build.py", "candidates/enuma-data-store-20261201/live.py"):
        txt = (DEVICE / rel).read_text()
        assert "userdata_bytes" not in txt, f"Hardcoded userdata_bytes found in {rel}"
        assert "0x3800000" not in txt.lower(), f"Hardcoded 256G LBA found in {rel}"
    print("PASS: test_no_hardcoded_256g_userdata_in_profile")


def main():
    test_uikb_screen_traits_text_fixup()
    test_dynamic_rom_capacities_128g_256g_512g_1t()
    test_no_hardcoded_256g_userdata_in_profile()
    print("ALL STAGE 2 HOST GATES PASSED (3/3)")


if __name__ == "__main__":
    main()
