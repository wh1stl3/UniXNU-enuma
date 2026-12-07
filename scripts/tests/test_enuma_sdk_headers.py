import importlib.util
import json
from pathlib import Path
import tarfile
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, DEVICE / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sdk = load("enuma_sdk_headers", "profiles/enuma/sdk-headers.py")
xnu = load("enuma_xnu_objects", "profiles/enuma/xnu-objects.py")


class SdkHeadersTests(unittest.TestCase):
    def test_official_installhdrs_target_and_output(self):
        args = sdk.install_arguments(Path("/tree"), Path("/tree/.cache/xnu-work"))
        self.assertEqual(args[:4], ["/usr/bin/make", "-C", "/tree/.cache/xnu-work", "installhdrs"])
        self.assertIn("SDKROOT=macosx", args)
        self.assertIn("DSTROOT=/tree/.cache/fakeroot", args)
        self.assertIn("RC_DARWIN_KERNEL_VERSION=23.6.0", args)
        self.assertIn("BUILD_LTO=0", args)

    def test_top_level_make_environment_does_not_inherit_config_recursion(self):
        env = sdk.install_environment(xnu, Path("/tree"))
        self.assertNotIn("CURRENT_BUILD_CONFIG", env)
        self.assertNotIn("OBJPATH", env)
        self.assertEqual(env["KERNEL_BUILD_DATE"], xnu.VERSION_DATE)
        self.assertEqual(env["UNIXNU_SDKROOT"], "/tree/.cache/fakeroot")

    def test_archive_preserves_relative_framework_symlinks(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            framework = root / "source/System/Library/Frameworks/Kernel.framework"
            headers = framework / "Versions/A/Headers/sys"
            headers.mkdir(parents=True)
            (headers / "types.h").write_text("header")
            (framework / "Versions/Current").symlink_to("A", target_is_directory=True)
            (framework / "Headers").symlink_to("Versions/Current/Headers", target_is_directory=True)
            archive = root / "sdk.tar"
            sdk.archive_sdk(root / "source", archive)
            destination = root / "unpacked"
            destination.mkdir()
            with tarfile.open(archive) as stream:
                stream.extractall(destination, filter="data")
            path = destination / "fakeroot/System/Library/Frameworks/Kernel.framework/Headers/sys/types.h"
            self.assertEqual(path.read_text(), "header")

    def test_profile_declares_all_xnu_source_inputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        xnu_inputs = {item["path"] for item in profile["nodes"]["xnu-objects"]["inputs"]
                      if "path" in item}
        sdk_inputs = {item["path"] for item in profile["nodes"]["sdk-headers"]["inputs"]
                      if "path" in item}
        self.assertTrue(xnu_inputs <= sdk_inputs)
        self.assertEqual(profile["nodes"]["sdk-headers"]["outputs"],
                         ["{out}/result/sdk.tar", "{out}/result/sdk.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
