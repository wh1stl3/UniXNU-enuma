import importlib.util
import json
from pathlib import Path
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, DEVICE / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


firehose = load("enuma_firehose", "profiles/enuma/firehose.py")
arm = load("enuma_arm_drivers", "profiles/enuma/arm-drivers.py")
xnu = load("enuma_xnu_objects", "profiles/enuma/xnu-objects.py")


class FirehoseTests(unittest.TestCase):
    def test_environment_keeps_git_exceptions_inside_private_tree(self):
        parent = {"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/private/git.config",
                  "GIT_ALLOW_PROTOCOL": "file", "GIT_NO_LAZY_FETCH": "1"}
        with mock.patch.dict(xnu.os.environ, parent, clear=True):
            env = firehose.environment(arm, xnu, Path("/tree"), Path("/work"))
        self.assertEqual(env["GIT_ALLOW_PROTOCOL"], "file")
        self.assertEqual(env["GIT_NO_LAZY_FETCH"], "1")
        self.assertEqual(env["GIT_CONFIG_GLOBAL"], "/private/git.config")
        self.assertNotIn("GIT_CONFIG_COUNT", env)
        self.assertEqual(env["DARWIN_TRIPLE"], "arm64-apple-ios17.0")
        self.assertIn("+-ffile-prefix-map=/work=/__enuma_build__", env["CCC_OVERRIDE_OPTIONS"])
        self.assertIn("+-fdebug-compilation-dir=/__enuma_build__", env["CCC_OVERRIDE_OPTIONS"])

    def test_profile_declares_generated_inputs_and_pinned_source(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["firehose"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "sdk-headers"])
        paths = {item["path"] for item in node["inputs"] if "path" in item}
        self.assertIn(str(firehose.SOURCE), paths)
        self.assertIn(str(firehose.BASE / "scripts/build-firehose.sh"), paths)
        recipe = next(item for item in node["inputs"]
                      if item.get("path") == str(firehose.BASE / "scripts/build-firehose.sh"))
        self.assertEqual(recipe["sha256"], "344ed028527d05fe4fdc1b009eadcb14dc1b258bf7e4e80886882f13ed62b9b6")
        self.assertIn("/usr/local/bin/unifdef", paths)
        self.assertEqual(node["outputs"], [
            "{out}/result/firehose_buffer.o", "{out}/result/libfirehose_kernel.a",
            "{out}/result/firehose_buffer_private.h", "{out}/result/firehose.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
