import importlib.util
import json
from pathlib import Path
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_headers", DEVICE / "profiles/enuma/headers.py")
headers = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(headers)


class HeaderNodeTests(unittest.TestCase):
    def test_generator_uses_private_environment_and_checks_perl_twice(self):
        parent = {"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/private/git.config",
                  "GIT_ALLOW_PROTOCOL": "file"}
        with mock.patch.dict(headers.xnu.os.environ, parent, clear=True), \
             mock.patch.object(headers.xnu, "check_perl") as perl, \
             mock.patch.object(headers.subprocess, "run") as run:
            headers.build(Path("/private/result/headers.tar"))
        self.assertEqual(perl.call_count, 2)
        args, kwargs = run.call_args
        self.assertEqual(args[0][2:], [str(headers.CORE), "headers",
                                      "--output", "/private/result/headers.tar"])
        self.assertEqual(kwargs["env"]["GIT_CONFIG_GLOBAL"], "/private/git.config")
        self.assertNotIn("GIT_CONFIG_COUNT", kwargs["env"])
        self.assertEqual(kwargs["env"]["GIT_ALLOW_PROTOCOL"], "file")
        self.assertEqual(kwargs["env"]["PATH"],
                         "/opt/unixnu-linux/CommandLineTools/usr/bin:/opt/unixnu-linux/bin:"
                         "/usr/local/bin:/usr/bin:/bin")
        self.assertTrue(kwargs["check"])

    def test_changed_perl_stops_before_generator(self):
        with mock.patch.dict(headers.xnu.os.environ, {"GIT_CONFIG_NOSYSTEM": "1",
                                                      "GIT_CONFIG_GLOBAL": "/private/git.config"}), \
             mock.patch.object(headers.xnu, "check_perl", side_effect=ValueError("changed")), \
             mock.patch.object(headers.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "changed"):
                headers.build(Path("/private/result/headers.tar"))
        run.assert_not_called()

    def test_changed_perl_stops_after_generator(self):
        with mock.patch.dict(headers.xnu.os.environ, {"GIT_CONFIG_NOSYSTEM": "1",
                                                      "GIT_CONFIG_GLOBAL": "/private/git.config"}), \
             mock.patch.object(headers.xnu, "check_perl", side_effect=[None, ValueError("changed")]), \
             mock.patch.object(headers.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "changed"):
                headers.build(Path("/private/result/headers.tar"))
        run.assert_called_once()

    def test_profile_uses_wrapper_and_declares_selected_tools(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["headers"]
        self.assertIn(str(DEVICE / "profiles/enuma/headers.py"), node["command"])
        pins = {item["path"]: item.get("sha256") for item in node["inputs"] if "path" in item}
        self.assertEqual(pins["/usr/local/bin/unifdef"],
                         "e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35")
        self.assertEqual(pins["/usr/bin/perl"], headers.xnu.PERL_SHA256)
        self.assertEqual(pins["/usr/bin/xcrun"],
                         "8da8a494abd47a6d484c217ac074c1759792732f048ffce3f65c114c5d641576")


if __name__ == "__main__":
    unittest.main()
