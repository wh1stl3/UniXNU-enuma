import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_abi_audit", DEVICE / "profiles/enuma/abi-audit.py")
audit = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(audit)


class AbiAuditTests(unittest.TestCase):
    def test_checked_rejects_first_failed_slot(self):
        self.assertEqual(audit.checked("slots", [(0, True), (1, True)])["passed"], 2)
        with self.assertRaisesRegex(ValueError, "slots: 1"):
            audit.checked("slots", [(0, True), (1, False), (2, False)])

    def test_audit_bundle_rejects_unexpected_member(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive_path = root / "input.tar"
            with tarfile.open(archive_path, "w") as archive:
                info = tarfile.TarInfo("../outside")
                info.size = 1
                archive.addfile(info, io.BytesIO(b"x"))
            with self.assertRaisesRegex(ValueError, "audit bundle differs"):
                audit.unpack(archive_path, root, "pmgr")

    def test_profile_rechecks_both_passes_and_three_groups(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        deps = [item["node"] for item in profile["nodes"]["abi-audit"]["inputs"] if "node" in item]
        self.assertEqual(deps, ["bootstrap-native", "bootstrap-prelink", "final-native", "final-prelink",
                                "display-binding", "hid-binding", "pmgr-binding"])


if __name__ == "__main__":
    unittest.main()
