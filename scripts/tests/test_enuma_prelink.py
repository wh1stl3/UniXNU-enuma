import importlib.util
import json
from pathlib import Path
import tomllib
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_prelink", DEVICE / "profiles/enuma/prelink.py")
prelink = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prelink)


class PrelinkTests(unittest.TestCase):
    def test_command_uses_ordered_os_profile_roots(self):
        profile = tomllib.loads(prelink.PROFILE.read_text())
        argv = prelink.command(Path("/native"), Path("/prelink"), profile)
        roots = [argv[index + 1] for index, value in enumerate(argv) if value == "--root"]
        self.assertEqual(roots, profile["kernel"]["prelink"]["roots"])
        self.assertEqual(len(roots), 31)
        self.assertIn("--slide=-0x1000000", argv)
        self.assertNotIn("--allow-missing", argv)

    def test_bootstrap_prelink_consumes_only_bootstrap_outputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["bootstrap-prelink"]
        self.assertIn({"node": "bootstrap-native", "kind": "generated"}, node["inputs"])
        self.assertEqual(node["outputs"], ["{out}/result/prelink.macho",
                                           "{out}/result/prelink.json"])


if __name__ == "__main__":
    unittest.main()
