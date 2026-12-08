import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_deferred_bootstrap", DEVICE / "profiles/enuma/deferred-bootstrap.py")
bootstrap = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bootstrap)


class DeferredBootstrapTests(unittest.TestCase):
    def test_only_expected_definitions_and_no_imports_are_accepted(self):
        defined = "\n".join(sorted(bootstrap.SYMBOLS)) + "\n"
        bootstrap.validate_symbols(defined, "")
        for defs, imports in ((defined + "_extra\n", ""), (defined, "_missing\n"), ("", "")):
            with self.subTest(defined=defs, imports=imports):
                with self.assertRaisesRegex(ValueError, "exactly six"):
                    bootstrap.validate_symbols(defs, imports)

    def test_each_function_must_be_a_single_trap(self):
        text = "".join(name + ":\n       0:\t20 00 20 d4\tbrk\t#0x1\n"
                       for name in sorted(bootstrap.FUNCTION_SYMBOLS))
        bootstrap.validate_code(text)
        for modified in (text.replace("brk\t#0x1", "nop", 1),
                         text + "       4:\tc0 03 5f d6\tret\n", ""):
            with self.subTest(text=modified):
                with self.assertRaisesRegex(ValueError, "exactly one trap"):
                    bootstrap.validate_code(modified)

    def test_hid_counter_must_be_four_byte_zero_fill(self):
        symbols = "0000000000000014 (__DATA,__common) external _native_touch_hid_reports\n"
        sections = "  1 __common 00000004 0000000000000014 BSS\n"
        bootstrap.validate_data(symbols, sections)
        for bad_symbols, bad_sections in (
                (symbols.replace("__common", "__data"), sections),
                (symbols, sections.replace("00000004", "00000008")),
                (symbols, sections.replace("BSS", "DATA")),
                (symbols.replace("0014", "0018"), sections)):
            with self.subTest(symbols=bad_symbols, sections=bad_sections):
                with self.assertRaisesRegex(ValueError, "four-byte zero-fill"):
                    bootstrap.validate_data(bad_symbols, bad_sections)

    def test_profile_is_bootstrap_only(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["deferred-bootstrap-stub"]
        self.assertEqual(node["outputs"],
                         ["{out}/result/deferred-bootstrap.o", "{out}/result/deferred-bootstrap.json"])
        self.assertNotIn({"node": "deferred-bootstrap-stub", "kind": "generated"},
                         profile["nodes"]["definition"]["inputs"])
        self.assertEqual(profile["status"], "blocked")


if __name__ == "__main__":
    unittest.main()
