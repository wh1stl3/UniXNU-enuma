import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_bsd_init", DEVICE / "profiles/enuma/bsd-init-object.py")
bsd_init = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bsd_init)


class BsdInitObjectTests(unittest.TestCase):
    SOURCE = ("bsd_init(void)\n{\n}\n"
              "\t\treturn;\n\t}\n\n"
              "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &abstime_ns);\n"
              "\tload_init_program(p);\n")

    def test_existing_observation_hooks(self):
        result = bsd_init.stage(self.SOURCE)
        for token in ("enuma_bp_checkpoint(1);", "enuma_bp_checkpoint(2);",
                      "enuma_storegeom_report();"):
            self.assertEqual(result.count(token), 1)

    def test_invalid_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                bsd_init.stage(text)

    def test_owner_and_keystore_flags(self):
        cwd, argv = bsd_init.command(Path("/headers"), Path("/bsd_init.c"), Path("/bsd_init.o"))
        self.assertEqual(cwd, Path("/headers/build/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT"))
        for flag in ("XNU_SHENG_PMGR=0", "XNU_OWNER_ROOT_AUDIT=1", "XNU_OWNER_ROOT_TRUST=1",
                     "XNU_ENUMA_KEYSTORE=1", "-DXNU_NATIVE_LEGACY_DISPLAY=1"):
            self.assertEqual(argv.count(flag), 1)
        self.assertNotIn("XNU_ENUMA_TIMEBASE_PROBE=1", argv)


if __name__ == "__main__":
    unittest.main()
