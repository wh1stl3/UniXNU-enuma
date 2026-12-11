import importlib.util
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_final_link", DEVICE / "profiles/enuma/final-link.py")
final = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(final)


class FinalLinkTests(unittest.TestCase):
    def test_final_command_contains_real_archives_not_placeholders(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            paths = lambda *names: [root / name for name in names]
            args = SimpleNamespace(
                output=root, cc=paths("libcc_kext.a"), firehose=paths("libfirehose_kernel.a"),
                corecrypto=paths("libcorecrypto_kernel_noasm-namespaced.a"),
                arm=paths("libArmDTPlatform.a", "libArmCpu.a", "libSoftwareAES.a"),
                support=paths("libShengUfs.a", "libRamBlock.a", "libAppleKeyStoreState.a"),
                pthread=paths("libpthread_kernel.a"), mockfs=paths("libmockfs_fixture.a"),
                pmgr=paths("libShengPlatformPower.a"), display=paths("libEnumaGopLegacy.a"),
                hid=paths("libShengHidInputStandin.a"), verified=paths("libVerifiedRootDependencies.a"),
                board=paths("EnumaUfsOwnerQuery.o", "libEnumaBootWatchdogPolicy.a"))
            argv = final.command(args, root, root / "link.filelist")
            self.assertIn("--ld-path=" + final.bootstrap.LD, argv)
            self.assertIn("--target=arm64-apple-ios17.0", argv)
            self.assertIn("-Wl,-oso_prefix," + str(root) + "/", argv)
            self.assertFalse(any("bootstrap.o" in arg for arg in argv))
            for name in ("libShengPlatformPower.a", "libEnumaGopLegacy.a", "libShengHidInputStandin.a"):
                self.assertEqual(sum(arg.endswith(name) for arg in argv), 1)
            order = ("libEnumaGopLegacy.a", "libAppleKeyStoreState.a",
                     "libEnumaBootWatchdogPolicy.a", "libShengHidInputStandin.a")
            positions = [next(i for i, arg in enumerate(argv) if arg.endswith(name)) for name in order]
            self.assertEqual(positions, sorted(positions))

    def test_profile_final_link_depends_on_three_real_groups(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        deps = [item["node"] for item in profile["nodes"]["final-native"]["inputs"] if "node" in item]
        self.assertTrue({"display-binding", "hid-binding", "pmgr-binding"} <= set(deps))
        self.assertNotIn("pmgr-bootstrap-stub", deps)
        self.assertNotIn("deferred-bootstrap-stub", deps)
        final_inputs = profile["nodes"]["final-native"]["inputs"]
        self.assertIn({"path": "profiles/enuma/final-link.py", "kind": "source"}, final_inputs)
        self.assertIn({"path": "profiles/enuma/bootstrap-link.py", "kind": "source"}, final_inputs)
        self.assertIn({"path": "profiles/enuma/merge-filelist.py", "kind": "source"}, final_inputs)


if __name__ == "__main__":
    unittest.main()
