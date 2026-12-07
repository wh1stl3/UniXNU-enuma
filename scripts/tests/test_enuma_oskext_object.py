import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_oskext", DEVICE / "profiles/enuma/oskext-object.py")
oskext = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(oskext)


class OskextObjectTests(unittest.TestCase):
    def test_libkern_cpp_configuration(self):
        headers, source, output = Path("/headers"), Path("/OSKext.cpp"), Path("/OSKext.cpo")
        cwd, argv = oskext.command(headers, source, output)
        self.assertEqual(cwd, headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/libkern/DEVELOPMENT")
        self.assertEqual(argv[argv.index("-xc++") + 1], str(source))
        self.assertIn("LIBKERN_KERNEL_PRIVATE", argv)
        self.assertIn("OSALLOCDEBUG=1", argv)
        self.assertIn("MACH_ASSERT", argv)
        self.assertNotIn("NETWORKING", argv)


if __name__ == "__main__":
    unittest.main()
