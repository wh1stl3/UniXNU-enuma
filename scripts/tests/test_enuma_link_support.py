import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_link_support", DEVICE / "profiles/enuma/link-support.py")
link_support = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(link_support)


class LinkSupportTests(unittest.TestCase):
    def test_component_manifest_remains_incomplete(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            groups = {}
            for group, names in link_support.GROUPS.items():
                groups[group] = []
                for name in names:
                    source = root / (group + "-" + name)
                    source.write_bytes(name.encode())
                    groups[group].append(source)
            output = root / "out"
            link_support.build(output, groups)
            manifest = json.loads((output / "components.json").read_text())
            expected = [name for names in link_support.GROUPS.values() for name in names]
            self.assertEqual(len(expected), 26)
            self.assertEqual(len(set(expected)), len(expected))
            self.assertFalse(manifest["link_closure_complete"])
            self.assertEqual([item["name"] for item in manifest["files"]], expected)
            for item in manifest["files"]:
                data = (output / item["name"]).read_bytes()
                self.assertEqual(item["sha256"], hashlib.sha256(data).hexdigest())

    def test_missing_group_output_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            groups = {group: [] for group in link_support.GROUPS}
            with self.assertRaises(ValueError):
                link_support.build(Path(temp) / "out", groups)

    def test_cli_and_profile_group_order(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["link-support"]
        expected = [name for names in link_support.GROUPS.values() for name in names]
        self.assertEqual(node["outputs"],
                         [f"{{out}}/result/{name}" for name in (*expected, "components.json")])
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            output = root / "out"
            argv = [sys.executable, "-B", str(DEVICE / "profiles/enuma/link-support.py"),
                    "--output", str(output)]
            dependencies = {item["node"] for item in node["inputs"] if "node" in item}
            for group, names in link_support.GROUPS.items():
                option = "--" + group
                ref = node["command"][node["command"].index(option) + 1]
                self.assertTrue(ref.startswith("{node:") and ref.endswith("}"))
                dependency = ref[6:-1]
                self.assertIn(dependency, dependencies)
                self.assertEqual(len(profile["nodes"][dependency]["outputs"]), len(names))
                argv.append(option)
                for name in names:
                    source = root / (group + "-" + name)
                    source.write_bytes(name.encode())
                    argv.append(str(source))
            subprocess.run(argv, check=True)
            manifest = json.loads((output / "components.json").read_text())
            self.assertEqual([item["name"] for item in manifest["files"]], expected)


if __name__ == "__main__":
    unittest.main()
