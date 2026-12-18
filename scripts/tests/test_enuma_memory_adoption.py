#!/usr/bin/env python3
"""Host simulation unit tests for enuma Stage 2b dynamic 6G/8G/12G RAM adoption."""

import json
import struct
import tomllib
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[2]
PATCH_PATH = DEVICE / "profiles/enuma/enuma-window-outside-memory-adoption.patch"
ADT_TOML = DEVICE / "profiles/enuma/adt-arkv.toml"
BOARD_TOML = DEVICE / "configs/enuma_ufs_boot.toml"
PIN_JSON = DEVICE / "profiles/enuma/unixnu-pin.json"

PAGE_SIZE = 0x1000
TWIG_MASK = 0x1FFFFF
G_PHYS_BASE = 0xC0000000
OWNED_SIZE = 0xAA000000  # 2.66 GiB
WINDOW_END = G_PHYS_BASE + OWNED_SIZE  # 0x16A000000

# Reserved hardware/firmware regions from uefi-enuma MemoryMapLib.c
ENUMA_RESERVED = [
    ("HYP", 0x80000000, 0x805D0000),
    ("SMEM", 0x80900000, 0x80B00000),
    ("TZApps", 0x82400000, 0x85E00000),
    ("PIL_ADSP_SDX55M", 0x86000000, 0x93200000),
    ("Display_GOP", 0x9C000000, 0x9E400000),
    ("UEFI_FD", 0x9FC00000, 0x9FF00000),
    ("Kernel_Resv", 0xA0000000, 0xB0000000),
    ("RAMOOPS", 0xB0000000, 0xB0400000),
    ("ATH11K_DMA", 0xB8000000, 0xBC000000),
    ("Main_Window", G_PHYS_BASE, WINDOW_END),
]


def simulate_arm_vm_outside_init(
    pairs: list[tuple[int, int]],
    reserved: list[tuple[int, int]],
    *,
    wanted: int = 1,
    g_phys_base: int = G_PHYS_BASE,
    window_size: int = OWNED_SIZE,
) -> tuple[int, int, list[tuple[int, int]]]:
    """Exact Python model of arm_vm_outside_init() in enuma-window-outside-memory-adoption.patch."""
    if not wanted:
        return 0, 0, []
    window_end = g_phys_base + window_size
    above_bytes = 0
    below_bytes = 0
    for base, size in pairs:
        end = base + size
        if end <= base:
            continue
        if base >= window_end:
            above_bytes += end - base
        elif base >= 0xB0400000 and end <= g_phys_base:
            below_bytes += end - base
    use_above = (above_bytes >= below_bytes) and (above_bytes != 0)
    if not use_above and below_bytes == 0:
        return 0, 0, []

    table: list[tuple[int, int]] = []

    def add_range(b: int, e: int, idx: int) -> None:
        for i in range(idx, len(reserved)):
            rb, rs = reserved[i]
            re_ = rb + rs
            if re_ <= rb or re_ <= b or rb >= e:
                continue
            if b < rb:
                add_range(b, rb, i + 1)
            if e > re_:
                add_range(re_, e, i + 1)
            return
        if b < 0xB0400000 and e > 0xB0000000:
            if b < 0xB0000000:
                add_range(b, 0xB0000000, idx)
            if e > 0xB0400000:
                add_range(0xB0400000, e, idx)
            return
        if b < 0xBC000000 and e > 0xB8000000:
            if b < 0xB8000000:
                add_range(b, 0xB8000000, idx)
            if e > 0xBC000000:
                add_range(0xBC000000, e, idx)
            return
        b = (b + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1)
        e = e & ~(PAGE_SIZE - 1)
        if b < e and len(table) < 16:
            table.append((b, e))

    for base, size in pairs:
        end = base + size
        if end <= base:
            continue
        if use_above:
            if base < window_end:
                continue
        else:
            if base < 0xB0400000 or end > g_phys_base:
                continue
        add_range(base, end, 0)

    if not table:
        return 0, 0, []
    low = min(b for b, _ in table) & ~TWIG_MASK
    high = (max(e for _, e in table) + TWIG_MASK) & ~TWIG_MASK
    if use_above:
        if low < window_end:
            low = (window_end + TWIG_MASK) & ~TWIG_MASK
    elif high > g_phys_base:
        high = g_phys_base & ~TWIG_MASK
    if high <= low or (high - low) > (10 << 30):
        return 0, 0, []
    return low, high, table


class EnumaMemoryAdoptionTests(unittest.TestCase):
    def _make_sku_pairs(self, total_gib: int) -> list[tuple[int, int]]:
        dram_end = 0x80000000 + (total_gib << 30)
        return [
            (0x93200000, 0x08A00000),                 # DXE Heap (must be ignored)
            (0xB0400000, G_PHYS_BASE - 0xB0400000),   # Low RAM below window (252 MiB)
            (WINDOW_END, dram_end - WINDOW_END),      # High RAM above window
        ]

    def _assert_zero_overlap(self, low: int, high: int, table: list[tuple[int, int]]) -> None:
        for name, rb, re_ in ENUMA_RESERVED:
            self.assertFalse(
                low < re_ and high > rb,
                f"outside span [0x{low:x}..0x{high:x}) overlaps {name} [0x{rb:x}..0x{re_:x})",
            )
            for b, e in table:
                self.assertFalse(
                    b < re_ and e > rb,
                    f"adopted run [0x{b:x}..0x{e:x}) overlaps {name} [0x{rb:x}..0x{re_:x})",
                )

    def test_6g_8g_12g_skus(self) -> None:
        kept = [(0xB0000000, 0x400000)]
        for gib, min_total_mib, max_total_mib in (
            (6, 5050, 5200),
            (8, 7050, 7200),
            (12, 11100, 11300),
        ):
            low, high, table = simulate_arm_vm_outside_init(self._make_sku_pairs(gib), kept)
            self.assertGreater(high, low, f"{gib}G SKU failed to adopt outside DRAM")
            self._assert_zero_overlap(low, high, table)
            adopted_mib = sum(e - b for b, e in table) >> 20
            total_mib = (OWNED_SIZE >> 20) + adopted_mib
            self.assertGreaterEqual(total_mib, min_total_mib, f"{gib}G total {total_mib} MiB too low")
            self.assertLessEqual(total_mib, max_total_mib, f"{gib}G total {total_mib} MiB too high")

    def test_low_side_excludes_ath11k_dma_arena(self) -> None:
        # Force low-side selection (no free RAM above main window) with empty kept list
        # to verify the in-kernel 0xB8000000..0xBC000000 defense-in-depth guard.
        low_only_pairs = [
            (0x93200000, 0x08A00000),                 # DXE Heap (< 0xB0400000, ignored)
            (0xB0400000, G_PHYS_BASE - 0xB0400000),   # 0xB0400000..0xC0000000 (252 MiB)
        ]
        for kept in ([], [(0xB0000000, 0x400000), (0xB8000000, 0x04000000)]):
            low, high, table = simulate_arm_vm_outside_init(low_only_pairs, kept)
            self.assertGreater(high, low)
            # Must split around 0xB8000000..0xBC000000: [0xB0400000..0xB8000000) and [0xBC000000..0xC0000000)
            self.assertEqual(table, [(0xB0400000, 0xB8000000), (0xBC000000, 0xC0000000)])
            for b, e in table:
                self.assertFalse(b < 0xBC000000 and e > 0xB8000000, "ath11k DMA arena must never be adopted")
                self.assertFalse(b < 0xB0400000 and e > 0xB0000000, "ramoops must never be adopted")

    def test_memory_outside_zero_fallback(self) -> None:
        low, high, table = simulate_arm_vm_outside_init(self._make_sku_pairs(8), [], wanted=0)
        self.assertEqual((low, high, table), (0, 0, []))

    def test_config_and_pin_invariants(self) -> None:
        board = tomllib.loads(BOARD_TOML.read_text(encoding="utf-8"))
        owned = int(str(board["payload"]["adt"]["owned_memory_size"]), 0)
        self.assertEqual(owned, OWNED_SIZE)
        self.assertLessEqual(owned, 0xB8000000)

        adt = tomllib.loads(ADT_TOML.read_text(encoding="utf-8"))
        outside_hex = adt["adt"]["chosen"]["bytes"]["darwinboot-memory-outside"]
        outside_raw = bytes.fromhex(outside_hex)
        self.assertEqual(len(outside_raw), 256)
        self.assertEqual(outside_raw, b"\x00" * 256)

        kept_raw = bytes.fromhex(adt["adt"]["chosen"]["bytes"]["darwinboot-memory-outside-kept"])
        self.assertEqual(len(kept_raw), 32)
        self.assertEqual(
            struct.unpack("<QQQQ", kept_raw),
            (0xB0000000, 0x400000, 0xB8000000, 0x04000000),
        )

        pin = json.loads(PIN_JSON.read_text(encoding="utf-8"))
        self.assertEqual(
            pin["pins"]["drivers/DarwinBoot"],
            "59fcf5d493a579d1a8a81b758a06686ff23f3910",
        )

        patch_text = PATCH_PATH.read_text(encoding="utf-8")
        self.assertIn('PE_parse_boot_argn("memory-outside"', patch_text)
        self.assertIn("0xB0400000ULL", patch_text)
        self.assertIn("0xB8000000ULL", patch_text)
        self.assertIn("0xBC000000ULL", patch_text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
