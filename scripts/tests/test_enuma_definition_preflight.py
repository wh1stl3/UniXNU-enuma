import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SCRIPT = DEVICE / "profiles/enuma/definition.py"
SPEC = importlib.util.spec_from_file_location(
    "enuma_link_support_for_definition", DEVICE / "profiles/enuma/link-support.py")
link_support = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(link_support)


class DefinitionPreflightTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        groups = {}
        for group, names in link_support.GROUPS.items():
            groups[group] = []
            for name in names:
                source = self.root / (group + "-" + name)
                source.write_bytes(name.encode())
                groups[group].append(source)
        self.components = self.root / "components"
        link_support.build(self.components, groups)
        names = [name for values in link_support.GROUPS.values() for name in values]
        self.paths = [self.components / name for name in (*names, "components.json")]
        self.output = self.root / "definition"

    def run_preflight(self):
        return subprocess.run([sys.executable, "-B", str(SCRIPT), "--components",
                               *(str(path) for path in self.paths), "--output", str(self.output)],
                              text=True, capture_output=True)

    def test_incomplete_closure_fails_without_output(self):
        result = self.run_preflight()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("XNU base object filelist, direct libraries", result.stderr)
        self.assertFalse(self.output.exists())

    def test_modified_component_is_rejected(self):
        self.paths[0].write_bytes(b"modified")
        result = self.run_preflight()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("link-support component mismatch: NativeUfs.o", result.stderr)
        self.assertFalse(self.output.exists())

    def test_complete_marker_does_not_enable_unimplemented_link(self):
        manifest = json.loads(self.paths[-1].read_text())
        manifest["link_closure_complete"] = True
        self.paths[-1].write_text(json.dumps(manifest))
        result = self.run_preflight()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unexpected link-support manifest", result.stderr)
        self.assertFalse(self.output.exists())

    def test_profile_binds_the_generated_components(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["definition"]
        self.assertIn({"node": "link-support", "kind": "generated"}, node["inputs"])
        self.assertIn("{node:link-support}", node["command"])
        self.assertEqual(node["outputs"], [
            "{out}/mach.development.bcm2837.unstripped.noctf",
            "{out}/kernel/kernel.macho",
        ])


if __name__ == "__main__":
    unittest.main()
