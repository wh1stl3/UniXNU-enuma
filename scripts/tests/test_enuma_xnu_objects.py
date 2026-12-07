import hashlib
import importlib.util
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
xnu = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(xnu)


class XnuObjectsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.objpath = self.root / "obj"
        self.objpath.mkdir()
        self.output = self.root / "result"
        self.output.mkdir()
        for name in xnu.COMPONENTS:
            directory = self.objpath / name / "DEVELOPMENT"
            directory.mkdir(parents=True)
            for base in ("second.o", "first.o"):
                path = directory / base
                path.write_bytes((name + base).encode())
                Path(str(path) + ".json").write_text("{}")
            (directory / f"{name}.filelist").write_text(
                f"{directory / 'second.o'}\n{directory / 'first.o'}\n")
        for name in xnu.METADATA:
            (self.objpath / name).write_bytes(name.encode())

    def test_filelists_preserve_component_and_object_order(self):
        xnu.export_objects(self.objpath, self.output, [])
        lines = (self.output / "link.filelist").read_text().splitlines()
        expected = [f"objects/{part}/DEVELOPMENT/{name}"
                    for part in xnu.COMPONENTS for name in ("second.o", "first.o")]
        self.assertEqual(lines, expected)
        manifest = json.loads((self.output / "objects.json").read_text())
        self.assertEqual(manifest["object_count"], len(expected))
        self.assertEqual([entry["path"] for entry in manifest["objects"]], expected)
        with tarfile.open(self.output / "xnu-objects.tar") as archive:
            self.assertTrue(set(expected).issubset(archive.getnames()))
            self.assertTrue(all(f"metadata/{name}" in archive.getnames() for name in xnu.METADATA))

    def test_duplicate_object_is_rejected(self):
        listing = self.objpath / "bsd/DEVELOPMENT/bsd.filelist"
        line = listing.read_text().splitlines()[0]
        listing.write_text(line + "\n" + line + "\n")
        with self.assertRaisesRegex(ValueError, "duplicate or missing"):
            xnu.component_objects(self.objpath)

    def test_missing_object_or_compile_record_is_rejected(self):
        obj = self.objpath / "osfmk/DEVELOPMENT/second.o"
        obj.unlink()
        with self.assertRaisesRegex(ValueError, "duplicate or missing"):
            xnu.component_objects(self.objpath)
        obj.write_bytes(b"restored")
        Path(str(obj) + ".json").unlink()
        with self.assertRaisesRegex(ValueError, "missing XNU compile record"):
            xnu.component_objects(self.objpath)

    def test_foreign_component_is_rejected(self):
        listing = self.objpath / "bsd/DEVELOPMENT/bsd.filelist"
        listing.write_text(str(self.objpath / "osfmk/DEVELOPMENT/first.o") + "\n")
        with self.assertRaisesRegex(ValueError, "outside its component"):
            xnu.component_objects(self.objpath)

    def test_make_flags_keep_candidate_personality(self):
        args = xnu.make_arguments(Path("/private/tree"))
        self.assertIn("KernelConfigTables.cpo_CFLAGS_ADD=-DXNU_NATIVE_AES=1 "
                      "-DXNU_NATIVE_RAM_BLOCK=1 -DXNU_NATIVE_UFS=1", args)
        self.assertNotIn("XNU_NATIVE_VIRTIO_BLOCK=1", " ".join(args))
        self.assertIn("-DXNU_ENUMA_KEYSTORE=1", " ".join(args))
        self.assertIn("-ffile-prefix-map=/private/tree=/__enuma_build__", " ".join(args))
        self.assertIn("-fdebug-compilation-dir=/__enuma_build__", " ".join(args))
        self.assertIn("-fmacro-prefix-map=/private/tree/.cache/xnu-work=/__enuma_xnu_source__",
                      " ".join(args))

    def test_git_configuration_is_inherited_from_buildkit(self):
        parent = {"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/private/git.config",
                  "GIT_ALLOW_PROTOCOL": "file", "ZERO_AR_DATE": "1"}
        with mock.patch.dict(xnu.os.environ, parent, clear=True):
            env = xnu.build_environment(self.root / "work")
        self.assertEqual({key: env[key] for key in parent}, parent)
        self.assertNotIn("GIT_CONFIG_COUNT", env)

    def test_missing_buildkit_git_configuration_is_rejected(self):
        with mock.patch.dict(xnu.os.environ, {}, clear=True):
            with self.assertRaisesRegex(ValueError, "buildkit Git configuration"):
                xnu.build_environment(self.root / "work")

    def test_xnu_version_stamp_is_fixed_and_declared(self):
        with mock.patch.dict(xnu.os.environ, {"GIT_CONFIG_NOSYSTEM": "1",
                                             "GIT_CONFIG_GLOBAL": "/private/git.config"}):
            env = xnu.build_environment(self.root / "work")
        make_env = xnu.make_environment(self.root / "work/tree")
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for value in (env, make_env):
            self.assertEqual(value["KERNEL_BUILD_DATE"], profile["parameters"]["kernel_build_date"])
            self.assertEqual(value["KERNEL_BUILD_OBJROOT"], profile["parameters"]["kernel_build_objroot"])
            self.assertEqual(value["TZ"], "UTC")

    def test_perl_pin_matches_profile_and_detects_tool_change(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        inputs = profile["nodes"]["xnu-objects"]["inputs"]
        self.assertEqual(next(item["sha256"] for item in inputs
                              if item.get("path") == "/usr/bin/perl"), xnu.PERL_SHA256)
        perl = self.root / "perl"
        perl.write_bytes(b"initial")
        with mock.patch.object(xnu, "PERL_SHA256", hashlib.sha256(b"initial").hexdigest()):
            xnu.check_perl(perl)
            perl.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "Perl tool digest changed"):
                xnu.check_perl(perl)

    def test_profile_declares_tools_selected_by_fixed_path(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for name in ("headers", "xnu-objects", "sdk-headers", "firehose"):
            pins = {item["path"]: item.get("sha256")
                    for item in profile["nodes"][name]["inputs"] if "path" in item}
            self.assertEqual(pins["/usr/local/bin/unifdef"],
                             "e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35")
            self.assertEqual(pins["/usr/local/bin/python3"],
                             "c5f068f0e33aa5ef0d8b2fccdc8cb91c78484ea15887937bd8c7b4585c3484a1")
            self.assertEqual(pins["/usr/bin/xcrun"],
                             "8da8a494abd47a6d484c217ac074c1759792732f048ffce3f65c114c5d641576")


if __name__ == "__main__":
    unittest.main()
