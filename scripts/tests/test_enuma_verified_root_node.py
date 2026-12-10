import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
import uuid


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_verified_root", DEVICE / "profiles/enuma/verified-root.py")
verified = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(verified)
VERIFIER = verified.load("enuma_policy_fixture", DEVICE / "scripts/verify-enuma-owner-policy.py")


PROVIDER_SPEC = importlib.util.spec_from_file_location(
    "enuma_verified_root_provider", DEVICE / "scripts/build-enuma-verified-root-provider.py")
provider = importlib.util.module_from_spec(PROVIDER_SPEC)
PROVIDER_SPEC.loader.exec_module(provider)


class ProviderOutputTests(unittest.TestCase):
    def test_accepts_new_directory_under_any_root(self):
        with tempfile.TemporaryDirectory() as root:
            target = Path(root) / "deep/work/provider"
            self.assertEqual(provider.new_output_dir(target), target.resolve())
            self.assertFalse(target.exists())

    def test_rejects_existing_directory_file_and_device_repo(self):
        with tempfile.TemporaryDirectory() as root:
            file = Path(root) / "artifact"
            file.write_text("x")
            for existing in (Path(root), file, DEVICE):
                with self.assertRaisesRegex(ValueError, "new directory"):
                    provider.new_output_dir(existing)


class VerifiedRootNodeTests(unittest.TestCase):
    def setUp(self):
        self.volume = uuid.UUID("04769D26-2CA0-4825-B443-E2E5F88300F2")
        self.view = VERIFIER.View()
        self.view.block_count = 2
        self.view.image_bytes = 8192
        self.view.generation = 1
        self.view.volume_uuid[:] = self.volume.bytes
        self.view.image_sha256[:] = bytes(range(32))
        self.report = {
            "base_commit": verified.PIN, "vr_open_exit": 0, "blocks_verified": 2,
            "raw_bytes": 8192, "policy_sha256": "policy", "anchor_sha256": "anchor",
            "generation": 1, "volume_uuid": str(self.volume).upper(),
            "image_sha256_signed": bytes(range(32)).hex(),
        }

    def check(self, status=0):
        verified.check_report(self.report, "policy", "anchor", self.view, status)

    def test_accepts_matching_report_and_signed_view(self):
        self.check()

    def test_rejects_mismatched_digest_and_incomplete_report(self):
        self.report["policy_sha256"] = "other"
        with self.assertRaisesRegex(ValueError, "declared inputs"):
            self.check()
        self.report["policy_sha256"] = "policy"
        self.report["blocks_verified"] = 1
        with self.assertRaisesRegex(ValueError, "declared inputs"):
            self.check()

    def test_rejects_failed_signature_or_different_view(self):
        with self.assertRaisesRegex(ValueError, "signed policy"):
            self.check(1)
        self.view.generation = 2
        with self.assertRaisesRegex(ValueError, "signed policy"):
            self.check()

    @unittest.skipUnless(os.environ.get("ENUMA_VERIFY_OWNER_POLICIES") == "1",
                         "explicit real-policy check required")
    def test_real_owner_policy_signatures(self):
        with tempfile.TemporaryDirectory(prefix="verified-root-test-", dir=DEVICE / "out") as work:
            results = verified.verify_policies(Path(work), VERIFIER)
        self.assertEqual([item["name"] for item in results], ["os", "systemos"])
        self.assertEqual([item["vr_host_open"] for item in results], [0, 0])

    def test_profile_declares_generated_and_fixed_inputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["verified-root"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "xnu-objects", "store-ufs"])
        paths = {item["path"] for item in node["inputs"] if "path" in item}
        self.assertIn("scripts/build-enuma-verified-root-provider.py", paths)
        self.assertIn("scripts/verify-enuma-owner-policy.py", paths)
        self.assertTrue({"/usr/include", "/usr/lib/gcc/x86_64-linux-gnu/11",
                         "/usr/lib/x86_64-linux-gnu/libcrypto.so.3"}.issubset(paths))
        self.assertTrue({str(verified.OWNER / name) for name in (
            "anchor.bin", "os-policy.bin", "systemos-policy.bin",
            "os-report.json", "systemos-report.json")}.issubset(paths))
        self.assertFalse(any("/out/" in path for path in paths))
        self.assertEqual(node["outputs"], ["{out}/result/libVerifiedRootDependencies.a",
                                           "{out}/result/verified-root.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
