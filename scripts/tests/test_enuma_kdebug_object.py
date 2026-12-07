import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_kdebug", DEVICE / "profiles/enuma/kdebug-object.py")
kdebug = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(kdebug)


class KdebugObjectTests(unittest.TestCase):
    SOURCE = ("// Support kdebug_trace(2).  64-bit arguments on K32 will get truncated\n"
              "kdebug_trace64(__unused struct proc *p, struct kdebug_trace64_args *uap,\n"
              "    __unused int32_t *retval)\n{\n\treturn 0;\n}\n")

    def test_observer_precedes_original_entry(self):
        result = kdebug.stage(self.SOURCE)
        self.assertEqual(result.count('#include "bb-trace.inc"'), 1)
        self.assertIn("\n{\n\tenuma_bb_observe(uap->code);\n\treturn 0;", result)

    def test_missing_or_duplicate_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchors differ"):
                kdebug.stage(text)

    def test_command_uses_bsd_private_flags_and_output(self):
        headers, source, output = Path("/headers"), Path("/kdebug.c"), Path("/kdebug.o")
        cwd, argv = kdebug.command(headers, source, output)
        self.assertIn(f"-ffile-prefix-map={output.parent.resolve()}=/__enuma_build__", argv)
        self.assertIn("-fdebug-compilation-dir=/__enuma_build__", argv)
        self.assertEqual(cwd, headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT")
        self.assertEqual(argv[argv.index("-o") + 1], str(output))
        self.assertIn("BSD_KERNEL_PRIVATE", argv)
        self.assertNotIn("MACH_KERNEL_PRIVATE", argv)
        self.assertNotIn("NETWORKING", argv)


if __name__ == "__main__":
    unittest.main()
