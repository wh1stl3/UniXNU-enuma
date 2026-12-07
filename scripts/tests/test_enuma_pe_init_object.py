import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_pe_init", DEVICE / "profiles/enuma/pe-init-object.py")
pe_init = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pe_init)


class PeInitObjectTests(unittest.TestCase):
    def test_platform_configuration_and_flags(self):
        headers, source, output = Path("/headers"), Path("/pe_init.c"), Path("/pe_init.o")
        cwd, argv = pe_init.command(headers, source, output)
        self.assertEqual(cwd, headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT")
        self.assertIn("PEXPERT_KERNEL_PRIVATE", argv)
        self.assertIn("XNU_DT_PANIC_REGION=1", argv)
        self.assertIn("-DXNU_NATIVE_LEGACY_DISPLAY=1", argv)
        self.assertIn("MACH_ASSERT", argv)
        self.assertIn("CRYPTO", argv)
        self.assertNotIn("MACH_KERNEL_PRIVATE", argv)


if __name__ == "__main__":
    unittest.main()
