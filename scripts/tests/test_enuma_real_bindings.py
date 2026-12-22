import hashlib
import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_real_bindings", DEVICE / "profiles/enuma/real-bindings.py")
bindings = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bindings)


class RealBindingsTests(unittest.TestCase):
    def test_replacement_requires_one_exact_anchor(self):
        self.assertEqual(bindings.one("a-b", "-", ":"), "a:b")
        for source in ("ab", "a--b"):
            with self.assertRaisesRegex(ValueError, "anchor differs"):
                bindings.one(source, "-", ":")

    def test_three_groups_depend_on_generated_bootstrap_prelink(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for group in ("display", "hid", "pmgr"):
            node = profile["nodes"][group + "-binding"]
            self.assertIn({"node": "bootstrap-prelink", "kind": "generated"}, node["inputs"])
            self.assertTrue(node["command"][2].endswith(f"binding_{group}.py"))
            self.assertIn({"path": "profiles/enuma/bindings_common.py", "kind": "source"}, node["inputs"])
            self.assertIn({"path": f"profiles/enuma/binding_{group}.py", "kind": "source"}, node["inputs"])
            self.assertEqual(len(node["outputs"]), 3)
            self.assertTrue(node["outputs"][2].endswith(group + "-audit.tar"))

    def test_gpu_and_board_use_isolated_entry_scripts(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for node_name, script_name in (("gpu-binding", "binding_gpu.py"),
                                       ("board-drivers", "binding_board.py")):
            node = profile["nodes"][node_name]
            self.assertEqual(node["command"][1], f"profiles/enuma/{script_name}")
            self.assertIn({"path": "profiles/enuma/bindings_common.py", "kind": "source"}, node["inputs"])
            self.assertIn({"path": f"profiles/enuma/{script_name}", "kind": "source"}, node["inputs"])
            self.assertFalse(any("real-bindings.py" in item.get("path", "") for item in node["inputs"]))

    def test_pinned_display_and_hid_sources_match_declared_hashes(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for group in ("display", "hid"):
            node = profile["nodes"][group + "-binding"]
            source_inputs = [item for item in node["inputs"]
                             if "/external/enuma-full-ext/" in item.get("path", "")]
            self.assertEqual(len(source_inputs), 3 if group == "display" else 2)
            for item in source_inputs:
                actual = hashlib.sha256(Path(item["path"]).read_bytes()).hexdigest()
                self.assertEqual(actual, item["sha256"])


if __name__ == "__main__":
    unittest.main()
