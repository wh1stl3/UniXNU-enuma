# SPDX-License-Identifier: BSD-2-Clause-Patent
from pathlib import Path
import re
import tempfile
import unittest

from test_enuma_store_v1 import (BLOCK, HISTORICAL_GPT_FILES, SCRIPTS, TOTAL, USER,
                                 FaultLU, fixture, missing_historical_gpt_files)
import enuma_twrp_gpt as twrp


class TwrpTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)
        self.commands = []
        self.calls = []
        self.change = None
        self.devices = b"List of devices attached\nother device\ntarget recovery\n"
        self.lu = FaultLU(fixture(bytes(BLOCK), count=64))
        self.reader = self.lu.read
        self.rows = self.rows_for(TOTAL, USER, TOTAL - 5)

    @staticmethod
    def rows_for(total, first, end):
        scsi = "/sys/devices/platform/soc/1d84000.ufshc/host2/target2:0:0/2:0:0:0"
        return ["0", "3.7.1_12-15.0", "enuma", "qcom", "12345678-abcd-abcd-abcd-123456789abc",
                "/dev/block/sdz34", f"{scsi}/block/sdz/sdz34", scsi, "4096", str(total * 8),
                str(first * 8), str((end - first) * 8), "65:128", "259:2", "41:80", "103:2"]

    def call(self, *argv):
        self.commands.append(argv)
        if argv == ("devices", "-l"):
            return self.devices
        if argv[2:] == ("shell", "-T", "getprop ro.product.device"):
            return b"nuwa\n" if argv[1] == "other" else b"enuma\n"
        assert argv[:2] == ("-s", "target")
        if argv[2:] == ("shell", "-T", twrp.PROBE):
            rows = self.change if len(self.calls) == 4 and self.change else self.rows
            return ("\n".join(rows) + "\n").encode("ascii")
        assert argv[2] == "exec-out"
        match = re.fullmatch(r"dd if=/dev/block/sdz bs=4096 skip=(\d+) count=(\d+) "
                             r"2>/dev/null && printf '\\nENUMA_GPT_OK\\n'", argv[3])
        assert match is not None
        lba, count = map(int, match.groups())
        self.calls.append((lba, count))
        raw = self.reader(lba, count)
        return raw + twrp.MARK

    def run_capture(self, digest=twrp.RECEIPT):
        report = {"expected_gpt_sha256": digest}
        twrp.capture(self.call, self.out, report)
        return report

    def test_valid_content_but_receipt_mismatch(self):
        report = self.run_capture()
        self.assertFalse(report["receipt_match"])
        self.assertEqual(self.calls, [(1, 1), (TOTAL - 1, 1), (2, 2), (TOTAL - 5, 2)])
        self.assertEqual(len(report["segments"]), 4)
        self.assertEqual((self.out / "backup-entries.bin").stat().st_size, 8192)

    def test_historical_fixture_matches_only_historical_receipt(self):
        cache = SCRIPTS.parent / ".cache/android-ufs-identity-gpt-20261114-201917"
        missing = missing_historical_gpt_files(cache)
        if missing:
            paths = [str((cache / name).relative_to(SCRIPTS.parent)) for name in missing]
            self.skipTest("historical GPT raw unavailable; original bytes cannot be recovered from summaries; "
                          "restore original files at: " + ", ".join(paths))
        self.rows = self.rows_for(61880320, 2686976, 61880315)
        blocks = {(1, 1): (cache / "gpt-primary-lba0-1.bin").read_bytes()[BLOCK:],
                  (2, 2): (cache / "gpt-primary-entries-lba2-3.bin").read_bytes(),
                  (61880319, 1): (cache / "gpt-backup-head-lba61880319.bin").read_bytes(),
                  (61880315, 2): (cache / "gpt-backup-entries-lba61880315-16.bin").read_bytes()}
        self.reader = lambda lba, count: blocks[lba, count]
        expected = "54eeb8023b9b90692c278d887ea7b45a41a3d31144202a1d224d2a8e99c7926e"
        self.assertTrue(self.run_capture(expected)["receipt_match"])
        self.assertNotEqual(expected, twrp.RECEIPT)

    def test_historical_fixture_availability(self):
        self.assertEqual(missing_historical_gpt_files(self.out / "absent"), HISTORICAL_GPT_FILES)
        self.assertEqual(missing_historical_gpt_files(self.out), HISTORICAL_GPT_FILES)
        for name in HISTORICAL_GPT_FILES:
            (self.out / name).write_bytes(b"")
            self.assertNotIn(name, missing_historical_gpt_files(self.out))
        self.assertEqual(missing_historical_gpt_files(self.out), ())

    def test_ambiguous_or_offline_devices_do_not_read(self):
        for listing in (b"target recovery\nduplicate recovery\n", b"target recovery\nunknown offline\n"):
            with self.subTest(listing=listing), self.assertRaises(ValueError):
                self.devices = b"List of devices attached\n" + listing
                self.run_capture()
        self.assertEqual(self.calls, [])

    def test_root_partition_controller_and_geometry_gates(self):
        baseline = self.rows.copy()
        for index, value, error in ((0, "2000", "root"), (1, "", "TWRP"), (5, "/dev/block/dm-0", "direct"),
                                    (7, self.rows[7][:-1] + "1", "LUN 0"), (8, "512", "geometry"),
                                    (14, "41:81", "device numbers")):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, error):
                self.rows = baseline.copy()
                self.rows[index] = value
                self.run_capture()
        self.assertEqual(self.calls, [])

    def test_short_dd_stops_without_next_read(self):
        self.reader = lambda *_: bytes(BLOCK - 1)
        with self.assertRaisesRegex(ValueError, "primary-header: failed dd"):
            self.run_capture()
        self.assertEqual(self.calls, [(1, 1)])
        self.assertEqual(list(self.out.iterdir()), [])

    def test_bad_backup_header_stops_before_entries(self):
        self.lu.blocks[TOTAL - 1] = bytes(BLOCK)
        with self.assertRaisesRegex(ValueError, "unsupported GPT header"):
            self.run_capture()
        self.assertEqual(self.calls, [(1, 1), (TOTAL - 1, 1)])

    def test_bad_backup_array(self):
        self.lu.blocks[TOTAL - 5] = bytes(BLOCK)
        with self.assertRaisesRegex(ValueError, "entry CRC or copy mismatch"):
            self.run_capture()

    def test_sysfs_userdata_must_match_gpt(self):
        self.rows = self.rows_for(TOTAL, USER + 1, TOTAL - 5)
        with self.assertRaisesRegex(ValueError, "GPT and sysfs userdata disagree"):
            self.run_capture()

    def test_boot_change_rejects_capture(self):
        self.change = self.rows.copy()
        self.change[4] = "12345678-abcd-abcd-abcd-000000000000"
        with self.assertRaisesRegex(ValueError, "changed during capture"):
            self.run_capture()


if __name__ == "__main__":
    unittest.main()
