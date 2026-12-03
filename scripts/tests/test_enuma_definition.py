import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("definition", DEVICE / "scripts/build-enuma-definition.py")
definition = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(definition)


class DefinitionTests(unittest.TestCase):
    def test_profile_exposes_only_two_outputs(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        self.assertEqual(list(profile["nodes"]), ["definition"])
        self.assertEqual(profile["nodes"]["definition"]["outputs"], [
            "{out}/mach.development.bcm2837.unstripped.noctf",
            "{out}/kernel/kernel.macho",
        ])

    def test_pmgr_manifest_uses_private_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            device, feeds, out = root / "device", root / "feeds", root / "out"
            device.mkdir()
            feeds.mkdir()
            out.mkdir()
            (feeds / "marker").write_text("source")
            template = root / "pmgr.json"
            template.write_text(json.dumps({"donor": "/donor", "donor_sha256": "hash"}))
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "FEEDS", feeds), \
                    mock.patch.object(definition, "TEMPLATE", template):
                overlay, output, inputs = definition.prepare_output(out)
            tree = output / definition.WORK / "tree"
            manifest = json.loads((tree / "build/sheng-platform-power/inputs.json").read_text())
            self.assertEqual(manifest, inputs)
            self.assertEqual(manifest["tree"], str(tree))
            self.assertEqual(manifest["donor"], "/donor")
            self.assertEqual((overlay / "board.toml").readlink(), device / "configs/enuma_observation.toml")
            self.assertEqual((output / "feeds/marker").read_text(), "source")

    def test_environment_discards_inherited_linker_flags(self):
        with mock.patch.dict("os.environ", {"LDFLAGS_KERNEL_ONLY": "bad", "UNIFDEF": "bad"}):
            env = definition.environment()
        self.assertNotIn("LDFLAGS_KERNEL_ONLY", env)
        self.assertNotIn("UNIFDEF", env)

    def test_unbound_header_downloads_block_build(self):
        with self.assertRaisesRegex(RuntimeError, "header downloads are not bound"):
            definition.build(Path("/unused"))


if __name__ == "__main__":
    unittest.main()
