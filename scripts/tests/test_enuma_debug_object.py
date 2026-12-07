import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_debug", DEVICE / "profiles/enuma/debug-object.py")
debug = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(debug)


class DebugObjectTests(unittest.TestCase):
    def test_observer_precedes_existing_machine_handler(self):
        result = debug.stage("void panic(void)\n{\n\t/* call machine-layer panic handler */\n}\n")
        self.assertEqual(result.count("enuma_bp_panic();"), 1)
        self.assertLess(result.index("enuma_bp_panic();"), result.index("/* call machine-layer"))

    def test_missing_or_duplicate_anchor_is_rejected(self):
        anchor = "\t/* call machine-layer panic handler */"
        for text in ("", anchor + anchor):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                debug.stage(text)


if __name__ == "__main__":
    unittest.main()
