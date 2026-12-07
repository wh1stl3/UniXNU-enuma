import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_iokit_bsd_init", DEVICE / "profiles/enuma/iokit-bsd-init-object.py")
iokit_bsd_init = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(iokit_bsd_init)


class IokitBsdInitObjectTests(unittest.TestCase):
    def test_owner_manifest_and_iokit_configuration(self):
        headers = Path("/headers")
        source, output = Path("/IOKitBSDInit.cpp"), Path("/IOKitBSDInit.cpo")
        cwd, argv = iokit_bsd_init.command(headers, source, output)
        self.assertEqual(cwd, headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT")
        self.assertEqual(argv[argv.index("-xc++") + 1], str(source))
        self.assertEqual(argv.count("XNU_OWNER_BOOT_MANIFEST=1"), 1)
        self.assertEqual(argv.count("IOASSERT=1"), 1)
        self.assertIn("IOKIT_KERNEL_PRIVATE", argv)
        self.assertIn("DRIVERKIT_PRIVATE=1", argv)
        self.assertNotIn("LIBKERN_KERNEL_PRIVATE", argv)
        self.assertEqual(iokit_bsd_init.PATCH.name, "offline-owner-boot-manifest.patch")


if __name__ == "__main__":
    unittest.main()
