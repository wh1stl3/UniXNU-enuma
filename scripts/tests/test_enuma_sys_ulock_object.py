import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_sys_ulock", DEVICE / "profiles/enuma/sys-ulock-object.py")
sys_ulock = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sys_ulock)


class SysUlockObjectTests(unittest.TestCase):
    def test_stage_preserves_source_and_appends_existing_observer(self):
        source = b"void original(void) {}\n"
        self.assertEqual(sys_ulock.stage(source), source + b'\n#include "wait-owner.inc"\n')


if __name__ == "__main__":
    unittest.main()
