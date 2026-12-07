import importlib.util
from pathlib import Path
import unittest
from unittest.mock import Mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_io_user_client", DEVICE / "profiles/enuma/io-user-client-object.py")
io_user_client = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(io_user_client)


class IoUserClientObjectTests(unittest.TestCase):
    def test_reuses_candidate_transforms_in_order(self):
        recipe = Mock()
        recipe.iokit.return_value = "legacy"
        recipe.chain_iokit.return_value = "chain"
        self.assertEqual(io_user_client.stage("base", recipe), "chain")
        recipe.iokit.assert_called_once_with("base")
        recipe.chain_iokit.assert_called_once_with("legacy")

    def test_iokit_flags(self):
        cwd, argv = io_user_client.command(Path("/headers"), Path("/IOUserClient.cpp"),
                                           Path("/IOUserClient.cpo"))
        self.assertEqual(cwd, Path("/headers/build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"))
        self.assertEqual(argv.count("XNU_NATIVE_MOBILE_DISPLAY=0"), 1)
        self.assertEqual(argv.count("-DXNU_NATIVE_LEGACY_DISPLAY=1"), 1)
        self.assertNotIn("XNU_OWNER_BOOT_MANIFEST=1", argv)


if __name__ == "__main__":
    unittest.main()
