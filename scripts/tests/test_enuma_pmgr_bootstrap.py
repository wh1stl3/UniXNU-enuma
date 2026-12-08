import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_pmgr_bootstrap", DEVICE / "profiles/enuma/pmgr-bootstrap.py")
bootstrap = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bootstrap)


class PmgrBootstrapTests(unittest.TestCase):
    def test_only_explicit_placeholder_definition_is_accepted(self):
        bootstrap.validate_symbols("_sheng_pmgr_run\n", "")
        for defined, undefined in (("", ""), ("_sheng_pmgr_run\n_other\n", ""),
                                   ("_sheng_pmgr_run\n", "_missing\n")):
            with self.subTest(defined=defined, undefined=undefined):
                with self.assertRaisesRegex(ValueError, "define only"):
                    bootstrap.validate_symbols(defined, undefined)

    def test_profile_declares_bootstrap_object_but_not_final_archive(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["pmgr-bootstrap-stub"]
        self.assertEqual(node["outputs"],
                         ["{out}/result/pmgr-bootstrap.o", "{out}/result/pmgr-bootstrap.json"])
        self.assertNotIn({"node": "pmgr-bootstrap-stub", "kind": "generated"},
                         profile["nodes"]["definition"]["inputs"])
        self.assertEqual(profile["status"], "blocked")

    def test_exactly_one_trap_is_required(self):
        trap = "_sheng_pmgr_run:\n       0:\t20 00 20 d4\tbrk\t#0x1\n"
        bootstrap.validate_code(trap)
        for text in ("", trap + "       4:\tc0 03 5f d6\tret\n",
                     trap.replace("brk\t#0x1", "nop")):
            with self.subTest(text=text):
                with self.assertRaisesRegex(ValueError, "exactly one trap"):
                    bootstrap.validate_code(text)


if __name__ == "__main__":
    unittest.main()
