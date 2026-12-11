import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, DEVICE / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


merge = load("enuma_merge_filelist", "profiles/enuma/merge-filelist.py")
xnu = load("enuma_xnu_objects", "profiles/enuma/xnu-objects.py")
support = load("enuma_link_support", "profiles/enuma/link-support.py")


class MergeFilelistTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        objpath = self.root / "obj"
        objpath.mkdir()
        objects = []
        for component in xnu.COMPONENTS:
            directory = objpath / component / "DEVELOPMENT"
            directory.mkdir(parents=True)
            names = ["first.o"] + [Path(path).name for path in merge.REPLACEMENTS
                                   if path.startswith(component + "/")]
            for name in names:
                obj = directory / name
                obj.write_bytes((component + "/" + name).encode())
                Path(str(obj) + ".json").write_text("{}")
                objects.append(obj)
            (directory / f"{component}.filelist").write_text(
                "".join(str(directory / name) + "\n" for name in names))
        for name in xnu.METADATA:
            (objpath / name).write_bytes(name.encode())
        self.xnu_dir = self.root / "xnu"
        self.xnu_dir.mkdir()
        names = ["objects/" + obj.relative_to(objpath).as_posix() for obj in objects]
        entries = [{"path": name, "sha256": hashlib.sha256(obj.read_bytes()).hexdigest()}
                   for name, obj in zip(names, objects, strict=True)]
        metadata = [{"path": "metadata/" + name,
                     "sha256": hashlib.sha256((objpath / name).read_bytes()).hexdigest()}
                    for name in xnu.METADATA]
        (self.xnu_dir / "link.filelist").write_text("".join(name + "\n" for name in names))
        (self.xnu_dir / "objects.json").write_text(json.dumps(
            {"scope": "xnu-base-objects", "object_count": len(objects),
             "objects": entries, "metadata": metadata}))
        with tarfile.open(self.xnu_dir / "xnu-objects.tar", "w") as archive:
            for name, obj in zip(names, objects, strict=True):
                archive.add(obj, arcname=name)
                archive.add(Path(str(obj) + ".json"),
                            arcname="compile-records/" + name[len("objects/"):] + ".json")
            for name in xnu.METADATA:
                archive.add(objpath / name, arcname="metadata/" + name)
        self.xnu_paths = [self.xnu_dir / name
                          for name in ("xnu-objects.tar", "link.filelist", "objects.json")]
        groups = {}
        for group, names in support.GROUPS.items():
            groups[group] = []
            for name in names:
                path = self.root / (group + "-" + name)
                path.write_bytes((group + "/" + name).encode())
                groups[group].append(path)
        self.components = self.root / "components"
        support.build(self.components, groups)
        self.component_paths = [self.components / name
                                for names in support.GROUPS.values() for name in names]
        self.component_paths.append(self.components / "components.json")

    def test_merge_preserves_order_and_creates_relocatable_files(self):
        output = self.root / "result"
        merge.build(output, self.xnu_paths, self.component_paths)
        lines = (output / "link.filelist").read_text().splitlines()
        original = self.xnu_paths[1].read_text().splitlines()
        expected = []
        for line in original:
            name = merge.REPLACEMENTS.get(line.removeprefix("objects/"))
            expected.append("candidate/" + name if name else line)
            if line == "objects/" + merge.INSERT_AFTER:
                expected.extend("candidate/" + name for name in merge.INSERTIONS)
        self.assertEqual(lines, expected)
        manifest = json.loads((output / "filelist.json").read_text())
        self.assertFalse(manifest["link_closure_complete"])
        self.assertEqual(manifest["object_count"], len(original) + 3)
        self.assertEqual(len(manifest["replacements"]), 16)
        self.assertEqual([item["after"] for item in manifest["insertions"]],
                         ["candidate/kern_exec.o", "candidate/EnumaDataArkv.o", "candidate/EnumaDataArk.o"])
        combined = self.root / "combined"
        combined.mkdir()
        for archive_path in (self.xnu_paths[0], output / "candidate-objects.tar"):
            with tarfile.open(archive_path, "r:") as archive:
                archive.extractall(combined, filter="data")
        self.assertTrue(all((combined / line).is_file() for line in lines))

    def test_profile_node_executes_with_declared_outputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["ordered-xnu-filelist"]
        self.assertEqual([entry["node"] for entry in node["inputs"] if "node" in entry],
                         ["xnu-objects", "link-support"])
        self.assertEqual(node["outputs"], ["{out}/result/candidate-objects.tar",
                                          "{out}/result/link.filelist",
                                          "{out}/result/filelist.json"])
        output = self.root / "cli"
        subprocess.run([sys.executable, "-B", str(DEVICE / "profiles/enuma/merge-filelist.py"),
                        "--xnu", *map(str, self.xnu_paths),
                        "--components", *map(str, self.component_paths),
                        "--output", str(output)], check=True)
        self.assertTrue(all((output / Path(path).name).is_file() for path in node["outputs"]))
        self.assertEqual(next(reversed(profile["nodes"])), "bootimg")

    def test_missing_and_duplicate_replacement_sites_are_rejected(self):
        lines, hashes = merge.xnu_inputs(*self.xnu_paths)
        candidates = merge.candidate_inputs(self.component_paths)
        site = "objects/" + next(iter(merge.REPLACEMENTS))
        with self.assertRaisesRegex(ValueError, "missing XNU replacement site"):
            merge.merge([line for line in lines if line != site], hashes, candidates)
        with self.assertRaisesRegex(ValueError, "duplicate XNU filelist"):
            merge.merge(lines + [site], hashes, candidates)

    def test_changed_component_is_rejected(self):
        (self.components / "kern_exec.o").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "candidate component mismatch: kern_exec.o"):
            merge.build(self.root / "result", self.xnu_paths, self.component_paths)

    def test_changed_xnu_digest_is_rejected(self):
        manifest = json.loads(self.xnu_paths[2].read_text())
        manifest["objects"][0]["sha256"] = "0" * 64
        self.xnu_paths[2].write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "XNU archive digest mismatch"):
            merge.build(self.root / "result", self.xnu_paths, self.component_paths)

    def test_filelist_must_match_manifest(self):
        self.xnu_paths[1].write_text("objects/bsd/DEVELOPMENT/foreign.o\n")
        with self.assertRaisesRegex(ValueError, "filelist differs"):
            merge.build(self.root / "result", self.xnu_paths, self.component_paths)

    def test_invalid_archive_paths_are_rejected(self):
        for name in ("objects/../evil.o", "/objects/evil.o", "objects\\evil.o",
                     "objects/./evil.o"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "invalid archived path"):
                merge.checked_name(name, "objects/")


if __name__ == "__main__":
    unittest.main()
