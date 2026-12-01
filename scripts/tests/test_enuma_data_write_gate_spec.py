# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic specification model, not an implementation of the kernel gate."""
import struct
import sys
import unittest
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from store_placement_v1 import gpt

TOTAL = 61880320
USER_START, USER_END = 2686976, 61880315
END = USER_END
START = ((END - 2097152) // 256) * 256
DISK = uuid.UUID(int=1)
TYPE = uuid.UUID(int=2)
USER = uuid.UUID(int=3)
VOLUME = uuid.UUID(int=4)


def header_crc(raw):
    struct.pack_into("<I", raw, 16, 0)
    struct.pack_into("<I", raw, 16, zlib.crc32(raw[:92]))


def fixture():
    table = bytearray(16384)
    table[:16], table[16:32] = TYPE.bytes_le, USER.bytes_le
    struct.pack_into("<QQ", table, 32, USER_START, USER_END - 1)
    name = "userdata".encode("utf-16le")
    table[56:56 + len(name)] = name
    header = bytearray(gpt.BLOCK)
    struct.pack_into("<8sIIIIQQQQ16sQIII", header, 0, b"EFI PART", 0x10000, 92, 0, 0,
                     1, TOTAL - 1, 6, TOTAL - 6, DISK.bytes_le, 2, 128, 128, zlib.crc32(table))
    header_crc(header)
    first_mib = bytearray(1024 * 1024)
    first_mib[32:36] = b"NXSB"
    return header, table, first_mib


def spec_gate(header, table, first_mib, volume, *, lun=0, block=gpt.BLOCK, total=TOTAL,
              enabled=1, root_end=4977664, occupied=(), write=(START, 1)):
    gpt.require(enabled == 1 and lun == 0 and block == gpt.BLOCK and total == TOTAL, "boot or LU")
    h = gpt.header(bytes(header), 1, total)
    gpt.require(uuid.UUID(bytes_le=h["guid"]) == DISK, "disk GUID")
    gpt.require(len(table) == h["table_bytes"] and zlib.crc32(table) == h["crc"], "table CRC")
    entries = []
    for pos in range(0, len(table), 128):
        entry = table[pos:pos + 128]
        if entry[:16] == bytes(16):
            gpt.require(entry == bytes(128), "nonzero unused entry")
            continue
        first, last = struct.unpack_from("<QQ", entry, 32)
        gpt.require(h["first"] <= first <= last <= h["last"], "partition bounds")
        identity = uuid.UUID(bytes_le=bytes(entry[16:32]))
        gpt.require(identity.int != 0, "unique GUID")
        name = bytes(entry[56:128]).decode("utf-16le").split("\0", 1)[0]
        entries.append((first, last + 1, identity, name, uuid.UUID(bytes_le=bytes(entry[:16]))))
    entries.sort()
    gpt.require(all(a[1] <= b[0] for a, b in zip(entries, entries[1:])), "partition overlap")
    gpt.require(len({e[2] for e in entries}) == len(entries), "duplicate GUID")
    users = [e for e in entries if e[3] == "userdata"]
    gpt.require(len(users) == 1 and users[0] == (USER_START, USER_END, USER, "userdata", TYPE),
                "userdata binding")
    gpt.require(USER_START <= root_end <= START - 1024 and START % 256 == 0 and
                USER_START <= START < END == USER_END and (END - START) * block >= 2146996224,
                "window geometry")
    gpt.require(all(a <= b and (b <= START or a >= END) for a, b in occupied), "window overlap")
    lba, count = write
    gpt.require(START <= lba < END and 0 < count <= END - lba and count <= 65535, "write extent")
    gpt.require(len(first_mib) == 1024 * 1024 and first_mib[32:36] == b"NXSB", "NXSB marker")
    gpt.require(volume == VOLUME, "parsed Data UUID")
    return True


class GateSpecTests(unittest.TestCase):
    def setUp(self):
        self.header, self.table, self.first_mib = fixture()

    def gate(self, **kwargs):
        return spec_gate(self.header, self.table, self.first_mib, VOLUME, **kwargs)

    def refresh_table_crc(self):
        struct.pack_into("<I", self.header, 88, zlib.crc32(self.table))
        header_crc(self.header)

    def test_normal_and_arithmetic(self):
        self.assertTrue(self.gate())
        self.assertEqual((START, END, END - START), (59782912, 61880315, 2097403))
        self.assertTrue(self.gate(write=(END - 1, 1), root_end=START - 1024))

    def test_write_extents_rejected(self):
        for extent in ((START - 1, 1), (END, 1), (END - 1, 2), (START, 0), (START, 65536)):
            with self.subTest(extent=extent), self.assertRaises(ValueError):
                self.gate(write=extent)

    def test_root_and_occupied_overlap_rejected(self):
        for args in ({"root_end": START - 1023}, {"occupied": [(START - 1, START + 1)]},
                     {"occupied": [(END - 1, END + 1)]}):
            with self.subTest(args=args), self.assertRaises(ValueError):
                self.gate(**args)

    def test_gpt_partition_overlap_rejected(self):
        self.table[128:144] = uuid.UUID(int=6).bytes_le
        self.table[144:160] = uuid.UUID(int=7).bytes_le
        struct.pack_into("<QQ", self.table, 160, START, START + 1)
        self.refresh_table_crc()
        with self.assertRaises(ValueError):
            self.gate()

    def test_identity_changes_rejected(self):
        for offset in (0, 16):
            with self.subTest(entry_offset=offset):
                self.setUp()
                self.table[offset] ^= 1
                self.refresh_table_crc()
                with self.assertRaises(ValueError):
                    self.gate()
        self.setUp()
        self.header[56] ^= 1
        header_crc(self.header)
        with self.assertRaises(ValueError):
            self.gate()

    def test_bad_crc_rejected(self):
        self.header[16] ^= 1
        with self.assertRaises(ValueError):
            self.gate()
        self.setUp()
        self.table[80] ^= 1
        with self.assertRaises(ValueError):
            self.gate()

    def test_capacity_lun_block_and_opt_in_rejected(self):
        for args in ({"total": TOTAL - 1}, {"lun": 1}, {"block": 512}, {"enabled": 0}, {"enabled": 2}):
            with self.subTest(args=args), self.assertRaises(ValueError):
                self.gate(**args)

    def test_userdata_resize_rejected(self):
        for first, last in ((USER_START + 1, USER_END - 1), (USER_START, USER_END - 2)):
            with self.subTest(first=first, last=last):
                self.setUp()
                struct.pack_into("<QQ", self.table, 32, first, last)
                self.refresh_table_crc()
                with self.assertRaises(ValueError):
                    self.gate()

    def test_missing_nxsb_and_wrong_volume_rejected(self):
        self.first_mib[32:36] = bytes(4)
        with self.assertRaises(ValueError):
            self.gate()
        self.setUp()
        with self.assertRaises(ValueError):
            spec_gate(self.header, self.table, self.first_mib, uuid.UUID(int=5))


if __name__ == "__main__":
    unittest.main()
