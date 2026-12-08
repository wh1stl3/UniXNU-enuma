import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, DEVICE / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


crypto = load("enuma_corecrypto", "profiles/enuma/corecrypto.py")
merge = load("enuma_merge_filelist", "profiles/enuma/merge-filelist.py")


class CorecryptoTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def xnu_inputs(self):
        values = {
            "objects/osfmk/DEVELOPMENT/example.o": b"object",
            "metadata/all-alias.exp": b"_real _alias\n",
            "compile-records/osfmk/DEVELOPMENT/example.o.json": b"{}",
        }
        archive = self.root / "xnu.tar"
        with tarfile.open(archive, "w") as out:
            for name, data in values.items():
                info = tarfile.TarInfo(name)
                info.size = len(data)
                out.addfile(info, io.BytesIO(data))
        listing = self.root / "link.filelist"
        listing.write_text("objects/osfmk/DEVELOPMENT/example.o\n")
        manifest = self.root / "objects.json"
        digest = lambda value: hashlib.sha256(value).hexdigest()
        manifest.write_text(json.dumps({
            "scope": "xnu-base-objects", "object_count": 1,
            "objects": [{"path": "objects/osfmk/DEVELOPMENT/example.o",
                         "sha256": digest(values["objects/osfmk/DEVELOPMENT/example.o"])}],
            "metadata": [{"path": "metadata/all-alias.exp",
                          "sha256": digest(values["metadata/all-alias.exp"])}],
        }))
        return archive, listing, manifest

    def test_xnu_names_come_from_checked_generated_objects_and_aliases(self):
        paths = self.xnu_inputs()
        tree = self.root / "tree"
        crypto.stage_xnu(tree, paths, merge)
        objroot = tree / crypto.OBJROOT
        entry, = (objroot / "link.filelist").read_text().splitlines()
        self.assertEqual(Path(entry).read_bytes(), b"object")
        self.assertEqual((objroot / "all-alias.exp").read_bytes(), b"_real _alias\n")

    def test_modified_xnu_object_is_rejected_before_staging(self):
        paths = self.xnu_inputs()
        manifest = json.loads(paths[2].read_text())
        manifest["objects"][0]["sha256"] = "0" * 64
        paths[2].write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "XNU archive digest mismatch"):
            crypto.stage_xnu(self.root / "tree", paths, merge)
        self.assertFalse((self.root / "tree").exists())

    def variant(self, namespaced):
        suffix = "-namespaced" if namespaced else ""
        archive = self.root / f"libcorecrypto_kernel_noasm{suffix}.a"
        archive.write_bytes(b"archive")
        sha = hashlib.sha256(archive.read_bytes()).hexdigest()
        report = {"source_revision": crypto.REVISION, "target": "arm64-apple-ios17.0",
                  "assembly_enabled": False, "failures": 0, "compiled_sources": 1,
                  "object_architecture_and_deployment_audited": 1,
                  "namespace_isolated": namespaced, "archive_sha256": sha}
        survey = {"duplicate_kernel_names": []}
        command = ["-target", "arm64-apple-ios17.0", *crypto.REQUIRED_FLAGS]
        if namespaced:
            command += ["-include", str(self.root / "namespace.h")]
        for name, data in (("build-report", report), ("link-survey", survey),
                           ("compile-command", command)):
            (self.root / f"{name}{suffix}.json").write_text(json.dumps(data))
        return report, survey, command

    def test_variant_checks_flags_and_namespace_collisions(self):
        self.variant(False)
        crypto.validate_variant(self.root, False, lambda p: hashlib.sha256(p.read_bytes()).hexdigest())
        _, survey, command = self.variant(True)
        crypto.validate_variant(self.root, True, lambda p: hashlib.sha256(p.read_bytes()).hexdigest())
        survey["duplicate_kernel_names"] = ["_collision"]
        (self.root / "link-survey-namespaced.json").write_text(json.dumps(survey))
        with self.assertRaisesRegex(ValueError, "still collides"):
            crypto.validate_variant(self.root, True, lambda p: hashlib.sha256(p.read_bytes()).hexdigest())
        survey["duplicate_kernel_names"] = []
        (self.root / "link-survey-namespaced.json").write_text(json.dumps(survey))
        command.remove("-DCC_USE_ASM=0")
        (self.root / "compile-command-namespaced.json").write_text(json.dumps(command))
        with self.assertRaisesRegex(ValueError, "compile flags"):
            crypto.validate_variant(self.root, True, lambda p: hashlib.sha256(p.read_bytes()).hexdigest())

    def test_profile_declares_producer_and_generated_inputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["corecrypto"]
        self.assertEqual([entry["node"] for entry in node["inputs"] if "node" in entry],
                         ["sdk-headers", "xnu-objects"])
        self.assertIn("{node:sdk-headers}", node["command"])
        self.assertIn("{node:xnu-objects}", node["command"])
        self.assertIn("{out}/result/libcorecrypto_kernel_noasm-namespaced.a", node["outputs"])
        self.assertIn("{out}/result/libcorecrypto_kernel_noasm.a", node["outputs"])
        self.assertNotIn({"node": "corecrypto", "kind": "generated"},
                         profile["nodes"]["definition"]["inputs"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
