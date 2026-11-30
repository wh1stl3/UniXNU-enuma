#!/usr/bin/env python3
import ctypes
import plistlib
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KEY = "MCMMetadataIdentifier"
TARGET = "com.apple.mobileactivationd"


class MetadataTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        library = Path(cls.tmp.name) / "metadata.so"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-shared", "-fPIC", str(ROOT / "package/EnumaDataArkMetadata.c"),
                        "-o", str(library)], check=True)
        cls.match = ctypes.CDLL(str(library)).enuma_data_ark_metadata_match
        cls.match.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        cls.match.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def check_bytes(self, data):
        return self.match(ctypes.create_string_buffer(data), len(data))

    def test_exact_match_and_nonmatches(self):
        for value, expected in [(TARGET, 1), (TARGET + ".other", 0),
                                ("systemgroup." + TARGET, 0), ("", 0)]:
            with self.subTest(value=value):
                data = plistlib.dumps({KEY: value, "other": "值"}, fmt=plistlib.FMT_BINARY)
                self.assertEqual(self.check_bytes(data), expected)

    def test_invalid_identifier(self):
        for obj in [{"other": TARGET}, {KEY: True}, {KEY: 9}, [KEY, TARGET]]:
            with self.subTest(obj=obj):
                self.assertEqual(self.check_bytes(plistlib.dumps(obj, fmt=plistlib.FMT_BINARY)), -1)

    def test_extended_dictionary_and_unicode_key(self):
        obj = {f"other-{i}": i for i in range(25)}
        obj["中文"] = "value"
        obj[KEY] = TARGET
        self.assertEqual(self.check_bytes(plistlib.dumps(obj, fmt=plistlib.FMT_BINARY)), 1)

    def test_truncation_and_corrupt_trailer(self):
        data = plistlib.dumps({KEY: TARGET}, fmt=plistlib.FMT_BINARY)
        for length in range(len(data)):
            self.assertEqual(self.check_bytes(data[:length]), -1, length)
        for offset, value in [(-26, 0), (-25, 0), (-1, 255)]:
            broken = bytearray(data)
            broken[offset] = value
            self.assertEqual(self.check_bytes(bytes(broken)), -1)

    def test_duplicate_identifier_is_rejected(self):
        data = bytearray(plistlib.dumps({KEY: TARGET, "second": "value"},
                                        fmt=plistlib.FMT_BINARY, sort_keys=False))
        trailer = data[-32:]
        offset_size, ref_size = trailer[6:8]
        top = int.from_bytes(trailer[16:24], "big")
        table = int.from_bytes(trailer[24:32], "big")
        top_offset = int.from_bytes(data[table + top * offset_size:
                                         table + (top + 1) * offset_size], "big")
        self.assertEqual(data[top_offset], 0xD2)
        first = data[top_offset + 1:top_offset + 1 + ref_size]
        data[top_offset + 1 + ref_size:top_offset + 1 + 2 * ref_size] = first
        self.assertEqual(self.check_bytes(bytes(data)), -1)


if __name__ == "__main__":
    unittest.main()
