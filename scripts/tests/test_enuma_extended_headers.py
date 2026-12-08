import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_extended_headers", DEVICE / "profiles/enuma/extended-headers.py")
extended = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(extended)


class ExtendedHeadersTests(unittest.TestCase):
    def test_private_checkout_is_declared_safe_for_extended_headers(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        environment = json.loads((DEVICE / "profiles/enuma/environment.json").read_text())
        command = profile["nodes"]["headers-extended"]["command"]
        self.assertEqual(command[command.index("--output") + 1], "{out}/extended-headers.tar")
        self.assertEqual(environment["safe_directories"]["headers-extended"],
                         ["{out}/headers-work/tree/.cache/xnu-work"])

    def test_generates_both_component_configurations(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = Path(temp)
            core = Mock()
            extended.generate(core, tree)
            self.assertEqual(core.run.call_count, 2)
            for call, part in zip(core.run.call_args_list, ("libkern", "pexpert"), strict=True):
                args = call.args[0]
                self.assertEqual(args[0], tree / ".cache/xnu-work/SETUP/config/doconf")
                self.assertEqual(args[args.index("-s") + 1], tree / ".cache/xnu-work" / part / "conf")
                self.assertEqual(call.kwargs["env"]["OBJROOT"], str(tree / "build/xnu/ios-obj"))


if __name__ == "__main__":
    unittest.main()
