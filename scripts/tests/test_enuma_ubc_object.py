import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_ubc", DEVICE / "profiles/enuma/ubc-object.py")
ubc = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ubc)


class UbcObjectTests(unittest.TestCase):
    def test_stage_report_keeps_existing_branches(self):
        source = "static uint8_t enuma_fx_bits;\nvoid report(void)\n{\n\t}\n}\n"
        result = ubc.stage_report(source)
        self.assertIn('#include "EnumaFixupDiag.inc"\nstatic uint8_t enuma_fx_bits;', result)
        self.assertIn("\t}\n\tenuma_fxd_report();\n}", result)

    def test_missing_or_duplicate_anchors_are_rejected(self):
        for text in ("", "static uint8_t enuma_fx_bits;" * 2):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                ubc.stage_report(text)

    def test_patch_section_excludes_the_following_file_header(self):
        target = "--- a/bsd/kern/ubc_subr.c\n+++ b/bsd/kern/ubc_subr.c\n@@ -1 +1 @@\n-a\n+b\n"
        for next_header in ("diff --git a/foo b/foo\n--- a/foo\n", "--- a/foo\n"):
            with self.subTest(next_header=next_header):
                self.assertEqual(ubc.patch_section(target + next_header), target)


if __name__ == "__main__":
    unittest.main()
