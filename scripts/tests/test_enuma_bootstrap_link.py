import importlib.util
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

from scripts.tests.test_enuma_merge_filelist import MergeFilelistTests, merge


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_bootstrap_link", DEVICE / "profiles/enuma/bootstrap-link.py")
link = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(link)


class BootstrapLinkTests(unittest.TestCase):
    def setUp(self):
        self.fixture = MergeFilelistTests("test_merge_preserves_order_and_creates_relocatable_files")
        self.fixture.setUp()
        self.addCleanup(self.fixture.doCleanups)
        self.ordered = self.fixture.root / "ordered"
        merge.build(self.ordered, self.fixture.xnu_paths, self.fixture.component_paths)
        self.paths = [self.ordered / name for name in
                      ("candidate-objects.tar", "link.filelist", "filelist.json")]

    def test_stages_only_the_validated_generated_filelist(self):
        root = self.fixture.root / "staged"
        root.mkdir()
        filelist = link.stage(self.fixture.xnu_paths, self.paths, self.fixture.component_paths, root)
        actual = filelist.read_text().splitlines()
        logical = self.paths[1].read_text().splitlines()
        self.assertEqual(actual, [str(root / name) for name in logical])
        self.assertTrue(all(Path(name).is_file() for name in actual))

    def test_rejects_changed_order_and_component_bytes(self):
        self.paths[1].write_text(self.paths[1].read_text() + "candidate/foreign.o\n")
        with self.assertRaisesRegex(ValueError, "filelist differs"):
            link.stage(self.fixture.xnu_paths, self.paths, self.fixture.component_paths,
                       self.fixture.root / "staged")
        self.paths[1].write_text("".join(line + "\n" for line in
            merge.merge(*merge.xnu_inputs(*self.fixture.xnu_paths),
                        merge.candidate_inputs(self.fixture.component_paths))[0]))
        (self.fixture.components / "kern_exec.o").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "component mismatch"):
            link.stage(self.fixture.xnu_paths, self.paths, self.fixture.component_paths,
                       self.fixture.root / "staged")

    def test_profile_wires_placeholders_only_to_bootstrap(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        bootstrap = profile["nodes"]["bootstrap-native"]
        dependencies = [item["node"] for item in bootstrap["inputs"] if "node" in item]
        self.assertIn("pmgr-bootstrap-stub", dependencies)
        self.assertIn("deferred-bootstrap-stub", dependencies)
        self.assertNotIn("definition", profile["nodes"])
        self.assertNotIn("abi-audit", profile["nodes"])
        self.assertNotIn({"node": "bootstrap-native", "kind": "generated"},
                         profile["nodes"]["final-native"]["inputs"])
        self.assertNotIn({"node": "bootstrap-native", "kind": "generated"},
                         profile["nodes"]["bootimg"]["inputs"])
        self.assertEqual(bootstrap["outputs"], ["{out}/result/native.macho",
                                                "{out}/result/native-link.map",
                                                "{out}/result/bootstrap.json"])
        self.assertIn({"path": "profiles/enuma/bootstrap-link.py", "kind": "source"},
                      bootstrap["inputs"])
        self.assertIn({"path": "profiles/enuma/merge-filelist.py", "kind": "source"},
                      bootstrap["inputs"])

    def test_link_order_includes_both_bootstrap_objects(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            args = SimpleNamespace(
                output=root, cc=[root / "libcc_kext.a"],
                firehose=[root / "libfirehose_kernel.a"],
                corecrypto=[root / "libcorecrypto_kernel_noasm-namespaced.a"],
                arm=[root / name for name in ("libArmDTPlatform.a", "libArmCpu.a", "libSoftwareAES.a")],
                support=[root / name for name in ("libShengUfs.a", "libRamBlock.a", "libAppleKeyStoreState.a")],
                pthread=[root / "libpthread_kernel.a"], mockfs=[root / "libmockfs_fixture.a"],
                pmgr=[root / "pmgr-bootstrap.o"], deferred=[root / "deferred-bootstrap.o"],
                verified=[root / "libVerifiedRootDependencies.a"],
                board=[root / "EnumaUfsOwnerQuery.o", root / "libEnumaBootWatchdogPolicy.a"])
            argv = link.command(args, root, root / "link.filelist")
            self.assertIn("--ld-path=" + link.LD, argv)
            self.assertIn("--target=arm64-apple-ios17.0", argv)
            self.assertIn("-Wl,-oso_prefix," + str(root) + "/", argv)
            self.assertLess(argv.index(str(root / "pmgr-bootstrap.o")),
                            argv.index(str(root / "deferred-bootstrap.o")))
            self.assertTrue(argv[-1].endswith("libEnumaBootWatchdogPolicy.a"))

    def test_stage_external_and_verify_no_temp_paths(self):
        with tempfile.TemporaryDirectory() as temporary:
            base = Path(temporary)
            upstream = base / ".bk-work/build-123/pmgr-456"
            upstream.mkdir(parents=True)
            obj = upstream / "pmgr-bootstrap.o"
            meta = upstream / "pmgr.json"
            obj.write_bytes(b"obj")
            meta.write_text("{}")
            root = base / "inputs"
            root.mkdir()
            args = SimpleNamespace(pmgr=[obj, meta])
            staged = link.stage_external(args, root, ("pmgr",))
            self.assertEqual(staged.pmgr[0], root / "external/pmgr/pmgr-bootstrap.o")
            self.assertEqual(staged.pmgr[0].read_bytes(), b"obj")
            self.assertEqual(staged.pmgr[1], meta)
            clean = base / "clean.macho"
            clean.write_bytes(b"external/pmgr/pmgr-bootstrap.o")
            link.verify_no_temp_paths(clean, (str(root),))
            for bad in (b".bk-work/build-123", str(root).encode()):
                leaked = base / "leaked.macho"
                leaked.write_bytes(bad)
                with self.assertRaisesRegex(ValueError, "forbidden path bytes"):
                    link.verify_no_temp_paths(leaked, (str(root),))


if __name__ == "__main__":
    unittest.main()
