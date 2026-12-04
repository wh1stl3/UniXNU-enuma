import importlib.util
import json
import os
from pathlib import Path
import sys
import unittest
from unittest import mock


PROFILE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("enuma_package", PROFILE / "package.py")
package = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(package)


class PackagingTests(unittest.TestCase):
    def setUp(self):
        self.profile = json.loads((PROFILE / "profile.json").read_text())

    def test_graph_and_generated_inputs(self):
        nodes = self.profile["nodes"]
        self.assertTrue({"definition", "payload", "bootimg"}.issubset(nodes))
        with mock.patch.object(sys, "path", [str(package.DEVICE.parent.parent / "buildkit"), *sys.path]):
            from bk.nodes import load_profile
            load_profile(PROFILE / "profile.json")
        for name, parent, output in (("payload", "definition", "payload.img"),
                                     ("bootimg", "payload", "boot.img")):
            node = nodes[name]
            self.assertIn({"node": parent, "kind": "generated"}, node["inputs"])
            self.assertIn("{node:" + parent + "}", node["command"])
            self.assertEqual(node["outputs"], ["{out}/" + output])

    def test_all_declared_inputs_resolve_without_history(self):
        root = (PROFILE / self.profile["root"]).resolve()
        nodes = self.profile["nodes"]
        for name, node in nodes.items():
            for item in node["inputs"]:
                with self.subTest(node=name, input=item):
                    self.assertNotEqual(item.get("kind"), "legacy")
                    if "node" in item:
                        self.assertIn(item["node"], nodes)
                        continue
                    path = (root / item["path"]).resolve(strict=True)
                    parts = path.parts
                    self.assertFalse(any(part == "out" and i + 1 < len(parts)
                                         and parts[i + 1] != "current"
                                         for i, part in enumerate(parts)), str(path))

    def test_packaging_input_paths_are_declared(self):
        root = (PROFILE / self.profile["root"]).resolve()
        nodes = self.profile["nodes"]
        for node, paths in (
            ("payload", (package.BOARD, package.LOCAL, package.TRUST, package.SEED)),
            ("bootimg", (package.BOARD, package.LOCAL, package.FD, package.DTB,
                         package.UEFI / "BootShim/BootShim.S",
                         package.UEFI / "Resources/Configs/enuma.toml",
                         package.UEFI / "Resources/Scripts/mkbootimg.py")),
        ):
            declared = {(root / item["path"]).resolve() for item in nodes[node]["inputs"]
                        if "path" in item}
            self.assertTrue(set(paths).issubset(declared))
            self.assertFalse(any("out" in path.parts for path in declared))

    def test_payload_passes_prelink_to_official_builder(self):
        inputs = [Path("/native"), Path("/prelink")]
        ctx = mock.Mock()
        with mock.patch.object(package, "prepare_context", return_value=ctx), \
                mock.patch.object(package.payload, "build") as build, \
                mock.patch.object(package.payload, "paths", return_value=(None, Path("/image"), None)), \
                mock.patch.object(package.shutil, "copyfile") as copy:
            package.build("payload", Path("/target"), inputs)
        build.assert_called_once_with(ctx, inputs[1])
        copy.assert_called_once_with(Path("/image"), Path("/target/payload.img"))

    def test_bootimg_passes_payload_to_official_builder(self):
        inputs = [Path("/payload")]
        ctx = mock.Mock()
        with mock.patch.object(package, "prepare_context", return_value=ctx), \
                mock.patch.object(package.bootimg, "build") as build:
            package.build("bootimg", Path("/target"), inputs)
        build.assert_called_once_with(ctx, package.UEFI, package.FD, package.DTB,
                                      inputs[0], Path("/target/boot.img"))

    def test_context_cli_binds_pinned_inputs_without_inherited_environment(self):
        out = package.DEVICE / "out" / "packaging-test"
        inputs = [Path("/native"), Path("/prelink")]
        with mock.patch.dict(os.environ, {"UNIXNU_UNIQUE_CHIP_ID": "not-the-configured-id"},
                             clear=True), \
                mock.patch.object(Path, "mkdir"), \
                mock.patch.object(Path, "symlink_to"), \
                mock.patch.object(package, "Context") as context:
            package.prepare_context(out, "payload", inputs)
            args = context.call_args.args[0]
            self.assertEqual(args.kernel, str(inputs[1]))
            self.assertEqual(args.trust_cache, str(package.TRUST))
            self.assertEqual(args.data_ramdisk, str(package.SEED))
            self.assertEqual(args.config, str(package.LOCAL))
            self.assertEqual(args.local_module, [f"soc:sm8250={package.SOC}"])
            self.assertNotIn("UNIXNU_UNIQUE_CHIP_ID", os.environ)
            self.assertEqual(os.environ["PATH"], "/usr/bin:/bin")
            context.return_value.refuse_example.assert_called_once_with()
            context.reset_mock()
            package.prepare_context(out, "bootimg", [Path("/payload")])
            args = context.call_args.args[0]
            self.assertEqual(args.ramdisk, "/payload")
            self.assertEqual(args.fd, str(package.FD))
            self.assertEqual(args.dtb, str(package.DTB))
            self.assertEqual(args.uefi, str(package.UEFI))
            self.assertEqual(args.output, str(out / "boot.img"))
            context.return_value.refuse_example.assert_called_once_with()


if __name__ == "__main__":
    unittest.main()
