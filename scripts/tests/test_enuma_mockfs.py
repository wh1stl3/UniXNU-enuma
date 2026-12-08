import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_mockfs", DEVICE / "profiles/enuma/mockfs.py")
mockfs = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mockfs)


class MockfsTests(unittest.TestCase):
    def test_patch_series_must_match_declared_order(self):
        series = "# ignored\n" + "\n".join("../../patches/" + name for name in mockfs.PATCHES)
        self.assertEqual(mockfs.selected_patches(series), list(mockfs.PATCHES))
        with self.assertRaisesRegex(ValueError, "patch order differs"):
            mockfs.selected_patches("\n".join(reversed(mockfs.PATCHES)))
        with self.assertRaisesRegex(ValueError, "patch order differs"):
            mockfs.selected_patches("\n".join(mockfs.PATCHES[:-1]))

    def test_command_retains_mockfs_enable(self):
        class FakeDirect:
            @staticmethod
            def retarget(record, headers, component, source, output):
                return Path("/cwd"), ["clang", "-D", "MOCKFS=1", str(source), str(output)]
        cwd, argv = mockfs.command(FakeDirect, {}, Path("/headers"),
                                   Path("/source.c"), Path("/out.o"))
        self.assertEqual(cwd, Path("/cwd"))
        self.assertEqual(argv[-1], "-DMOCKFS=1")

    def test_profile_declares_generated_and_pinned_inputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["mockfs"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "xnu-objects"])
        paths = {item["path"] for item in node["inputs"] if "path" in item}
        self.assertIn("profiles/enuma/direct-board.py", paths)
        source = Path(profile["source_trees"]["xnu"]["path"])
        self.assertIn({"tree": "xnu", "path": str(mockfs.SOURCE.relative_to(source))},
                      node["inputs"])
        self.assertIn(str(mockfs.SERIES), paths)
        self.assertEqual(node["outputs"], [
            "{out}/result/mockfs_fsnode.o", "{out}/result/mockfs_vfsops.o",
            "{out}/result/mockfs_vnops.o", "{out}/result/libmockfs_fixture.a",
            "{out}/result/mockfs.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
