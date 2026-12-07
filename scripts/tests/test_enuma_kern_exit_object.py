import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_kern_exit", DEVICE / "profiles/enuma/kern-exit-object.py")
kern_exit = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(kern_exit)


class KernExitObjectTests(unittest.TestCase):
    SOURCE = ("#include <kern/enuma_pid1.h>\n"
              "void\nproc_prepareexit(proc_t p, int rv, boolean_t perf_notify)\n{\n}\n")

    def test_existing_observers_are_added_once(self):
        result = kern_exit.stage(self.SOURCE)
        for token in ('#include "proc-events.h"', '#include "once-report.inc"',
                      '#include "ustack.inc"', "enuma_bp_capture_exit(p, rv, &event)",
                      "enuma_ustack_observe(p, rv, event.name,"):
            self.assertEqual(result.count(token), 1)

    def test_missing_or_duplicate_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                kern_exit.stage(text)


if __name__ == "__main__":
    unittest.main()
