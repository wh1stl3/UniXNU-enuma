import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, DEVICE / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


cc = load("enuma_cc_kext", "profiles/enuma/cc-kext.py")
arm = load("enuma_arm_drivers", "profiles/enuma/arm-drivers.py")
xnu = load("enuma_xnu_objects", "profiles/enuma/xnu-objects.py")


class CcKextTests(unittest.TestCase):
    def test_sdk_must_match_manifest(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            archive, manifest = root / "sdk.tar", root / "sdk.json"
            archive.write_bytes(b"sdk")
            data = {"scope": "xnu-installed-sdk-headers", "sdk_sha256": xnu.sha256(archive)}
            manifest.write_text(json.dumps(data))
            self.assertEqual(cc.validate_sdk(archive, manifest, xnu.sha256), data)
            archive.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "does not match"):
                cc.validate_sdk(archive, manifest, xnu.sha256)

    def test_environment_restricts_git_to_staged_checkouts(self):
        parent = {"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/private/git.config",
                  "GIT_ALLOW_PROTOCOL": "file", "GIT_NO_LAZY_FETCH": "1"}
        with mock.patch.dict(xnu.os.environ, parent, clear=True):
            env = cc.environment(arm, xnu, Path("/tree"), Path("/work"))
        self.assertEqual(env["GIT_ALLOW_PROTOCOL"], "file")
        self.assertEqual(env["GIT_NO_LAZY_FETCH"], "1")
        self.assertEqual(env["GIT_CONFIG_GLOBAL"], "/private/git.config")
        self.assertNotIn("GIT_CONFIG_COUNT", env)
        self.assertEqual(env["DARWIN_TRIPLE"], "arm64-apple-ios17.0")
        self.assertIn("+-ffile-prefix-map=/work=/__enuma_build__", env["CCC_OVERRIDE_OPTIONS"])
        self.assertIn("+-fdebug-compilation-dir=/__enuma_build__", env["CCC_OVERRIDE_OPTIONS"])

    def test_profile_declares_sdk_and_fixed_sources(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["cc-kext"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item], ["sdk-headers"])
        paths = {item["path"] for item in node["inputs"] if "path" in item}
        source = Path(profile["source_trees"]["xnu"]["path"])
        self.assertIn({"tree": "xnu", "path": str(cc.GETHOSTUUID.relative_to(source))},
                      node["inputs"])
        self.assertIn(str(cc.BASE / "scripts/linux/prepare-xnu.py"), paths)
        self.assertIn(str(DEVICE.parent / "external/enuma-full-ext/llvm-project"), paths)
        self.assertIn(str(DEVICE.parent / "external/enuma-full-ext/Libc"), paths)
        self.assertEqual(node["outputs"], ["{out}/result/libcc_kext.a", "{out}/result/cc-kext.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
