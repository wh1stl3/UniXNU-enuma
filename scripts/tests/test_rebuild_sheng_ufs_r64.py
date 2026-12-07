#!/usr/bin/env python3
"""Host-only checks of the r64 rebuild's input and closure guards."""

import hashlib
import difflib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "rebuild-sheng-ufs-r64.py"
spec = importlib.util.spec_from_file_location("rebuild_sheng_ufs_r64", SCRIPT)
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)

GENERATED_SCRIPT = SCRIPT.parent / "rebuild-sheng-ufs-generated-20261202.py"
spec = importlib.util.spec_from_file_location("rebuild_sheng_ufs_generated", GENERATED_SCRIPT)
generated = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generated)

OBSERVATION_SCRIPT = SCRIPT.parent / "build-enuma-r64-observation.py"
spec = importlib.util.spec_from_file_location("build_enuma_r64_observation", OBSERVATION_SCRIPT)
observation = importlib.util.module_from_spec(spec)
spec.loader.exec_module(observation)


class RebuildGuards(unittest.TestCase):
    def test_source_hash_mismatch_stops_before_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp)
            snapshot = device / builder.SNAPSHOT
            source = snapshot / "Source/native"
            source.mkdir(parents=True)
            original = source / "NativeUfs.cpp"
            original.write_text("original")
            command = snapshot / "compile-command.json"
            command.write_text("{}")
            pins = {
                "command_sha256": builder.digest(command),
                "tools": {},
                "source_files": {"native/NativeUfs.cpp": builder.digest(original)},
                "dependencies": [],
            }
            (snapshot / "input-pins.json").write_text(json.dumps(pins))
            output = device / "libShengUfs.a"
            output.write_bytes(b"existing archive")
            original.write_text("tampered")
            with mock.patch.object(builder, "run_checked") as run:
                with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                    builder.rebuild(device, output)
            run.assert_not_called()
            self.assertEqual(output.read_bytes(), b"existing archive")

    def test_extra_dependency_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            depfile = root / "deps.d"
            depfile.write_text("object.o: known.h unexpected.h\n")
            pins = {"dependencies": [{"root": "external", "path": str(root / "known.h")}]}
            with self.assertRaisesRegex(ValueError, "dependency closure changed"):
                builder.check_dependencies(depfile, root, pins, root / "Source")

    def test_relative_dependency_and_line_continuation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            depfile = root / "deps.d"
            depfile.write_text("object.o: known.h \\\n other.h\n")
            pins = {"dependencies": [
                {"root": "external", "path": str(root / "known.h")},
                {"root": "external", "path": str(root / "other.h")},
            ]}
            builder.check_dependencies(depfile, root, pins, root / "Source")

    def test_compiler_override_is_removed(self):
        with mock.patch.dict(os.environ, {"CCC_OVERRIDE_OPTIONS": "+-DNATIVE_UFS=1"}):
            self.assertNotIn("CCC_OVERRIDE_OPTIONS", builder.clean_environment())

    def test_compiler_failure_keeps_existing_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp)
            snapshot = device / builder.SNAPSHOT
            snapshot.mkdir(parents=True)
            (snapshot / "compile-command.json").write_text(json.dumps({"cwd": str(device)}))
            (snapshot / "input-pins.json").write_text("{}")
            output = device / "libShengUfs.a"
            output.write_bytes(b"existing archive")
            with mock.patch.object(builder, "validate_inputs"), \
                 mock.patch.object(builder, "compiler_command", return_value=["compiler"]), \
                 mock.patch.object(builder, "run_checked", side_effect=ValueError("compile failed")):
                with self.assertRaisesRegex(ValueError, "compile failed"):
                    builder.rebuild(device, output)
            self.assertEqual(output.read_bytes(), b"existing archive")

    def test_wrong_archive_keeps_existing_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp)
            snapshot = device / builder.SNAPSHOT
            snapshot.mkdir(parents=True)
            (snapshot / "compile-command.json").write_text(json.dumps({"cwd": str(device)}))
            pins = {
                "tools": {"ar": {"path": "ar"}},
                "expected_object_sha256": "ignored",
                "expected_archive_sha256": "expected",
            }
            (snapshot / "input-pins.json").write_text(json.dumps(pins))
            output = device / "libShengUfs.a"
            output.write_bytes(b"existing archive")

            def fake_run(args, cwd, env):
                if args[0] == "ar":
                    Path(args[2]).write_bytes(b"wrong archive")

            def fake_require_hash(path, expected):
                if path.name == "libShengUfs.a":
                    raise ValueError("SHA-256 mismatch")

            with mock.patch.object(builder, "validate_inputs"), \
                 mock.patch.object(builder, "compiler_command", return_value=["compiler"]), \
                 mock.patch.object(builder, "run_checked", side_effect=fake_run), \
                 mock.patch.object(builder, "check_dependencies"), \
                 mock.patch.object(builder, "require_hash", side_effect=fake_require_hash):
                with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                    builder.rebuild(device, output)
            self.assertEqual(output.read_bytes(), b"existing archive")


class ObservationGuards(unittest.TestCase):
    def test_nested_native_prefix_mapping_is_last(self):
        tree = Path("/generated/tree")
        native = tree / "build/sheng-ufs/work/source/native"
        mappings = observation.prefix_mappings(native, "/original/native", tree,
                                                "/original/tree", "/original/abi")
        self.assertEqual(mappings[0], f"-ffile-prefix-map={tree}=/original/tree")
        self.assertEqual(mappings[-1], f"-ffile-prefix-map={native}=/original/native")
        self.assertEqual(observation.prefix_mappings(native, "/original/native"),
                         [f"-ffile-prefix-map={native}=/original/native"])

    @unittest.skipUnless(Path("/opt/unixnu-linux/llvm/bin/clang-24").is_file(),
                         "pinned Linux clang is required")
    def test_nested_native_mapping_with_pinned_clang(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp) / "tree"
            native = tree / "build/sheng-ufs/work/source/native"
            native.mkdir(parents=True)
            source, obj = native / "probe.c", Path(tmp) / "probe.o"
            source.write_text("const char *source_path = __FILE__;\n")
            mappings = observation.prefix_mappings(native, "/original/native", tree,
                                                    "/original/tree", "/original/abi")
            subprocess.run(["/opt/unixnu-linux/llvm/bin/clang-24", "--target=arm64-apple-ios17.0",
                            "-c", str(source), "-o", str(obj), *mappings], check=True, capture_output=True,
                           env=builder.clean_environment())
            self.assertIn(b"/original/native/probe.c\0", obj.read_bytes())
            self.assertNotIn(str(tree).encode(), obj.read_bytes())

    def test_relocates_tree_and_checks_ignorelist(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp)
            old = "/historical/tree"
            old_abi = "/historical/storage-tree"
            ignorelist = tree / observation.IGNORELIST
            ignorelist.parent.mkdir(parents=True)
            original = f"src:{old}/.cache/xnu-work/osfmk/example.c\n".encode()
            ignorelist.write_bytes(original.replace(old.encode(), str(tree).encode()))
            pins = {"dependencies": [
                {"root": "external", "path": f"{old}/{observation.IGNORELIST}",
                 "sha256": hashlib.sha256(original).hexdigest()},
                {"root": "external", "path": f"{old}/.cache/fakeroot/a.h",
                 "sha256": "a" * 64},
                {"root": "external", "path": f"{old_abi}/{observation.ABI_INCLUDE}/IOKit/storage/a.h",
                 "sha256": "c" * 64},
                {"root": "source", "path": "native/NativeUfs.cpp", "sha256": "b" * 64},
            ]}
            record = {"cwd": old + observation.CWD_SUFFIX,
                      "argv": [f"-fsanitize-ignorelist={old}/{observation.IGNORELIST}",
                               f"{old}/.cache/xnu-work/iokit",
                               *(f"{old_abi}/{path}" for path in observation.ABI_PATHS)]}
            mapped_record, mapped_pins, original_tree, original_abi = observation.relocate_tree(record, pins, tree)
            self.assertEqual(original_tree, old)
            self.assertEqual(original_abi, old_abi)
            self.assertEqual(mapped_record["cwd"], str(tree) + observation.CWD_SUFFIX)
            self.assertEqual(mapped_record["argv"][0],
                             f"-fsanitize-ignorelist={tree}/{observation.IGNORELIST}")
            self.assertEqual(mapped_record["argv"][1], f"{tree}/.cache/xnu-work/iokit")
            self.assertEqual(mapped_pins["dependencies"][1]["path"], f"{tree}/.cache/fakeroot/a.h")
            self.assertEqual(mapped_pins["dependencies"][2]["path"],
                             f"{tree}/{observation.ABI_INCLUDE}/IOKit/storage/a.h")
            self.assertEqual(mapped_record["argv"][2:],
                             [f"{tree}/{path}" for path in observation.ABI_PATHS])
            self.assertEqual(pins["dependencies"][1]["path"], f"{old}/.cache/fakeroot/a.h")
            self.assertEqual(pins["dependencies"][2]["path"],
                             f"{old_abi}/{observation.ABI_INCLUDE}/IOKit/storage/a.h")
            missing_abi = dict(record, argv=record["argv"][:-1])
            with self.assertRaisesRegex(ValueError, "unexpected recorded storage ABI paths"):
                observation.relocate_tree(missing_abi, pins, tree)
            ignorelist.write_bytes(b"unexpected\n")
            with self.assertRaisesRegex(ValueError, "KASAN ignorelist differs"):
                observation.relocate_tree(record, pins, tree)

    def test_geometry_overlay_only_adds_condition_and_line_directives(self):
        device = SCRIPT.parent.parent
        original = (device / builder.SNAPSHOT / "Source/device/EnumaStoreGeometry.inc").read_text()
        overlay = (device / "package/EnumaStoreGeometry.inc").read_text()
        additions = {"#if !NATIVE_UFS_OBSERVATION_ONLY\n", "#line 19\n",
                     "#endif\n", "#line 26\n"}
        self.assertEqual("".join(line for line in overlay.splitlines(keepends=True)
                                 if line not in additions), original)

    @unittest.skipUnless(shutil.which("patch"), "patch is required")
    def test_native_patch_only_adds_conditional_and_line_directives(self):
        device = SCRIPT.parent.parent
        original = (device / builder.SNAPSHOT / "Source/native/NativeUfs.cpp").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            native = root / "native"
            native.mkdir()
            staged = native / "NativeUfs.cpp"
            staged.write_text(original)
            subprocess.run(["patch", "--batch", "--fuzz=0", "-p1", "-d", str(root), "-i",
                            str(device / "patches/isolated/enuma-r64-observation-guard.patch")],
                           check=True, capture_output=True)
            changes = list(difflib.ndiff(original.splitlines(), staged.read_text().splitlines()))
            self.assertFalse([line for line in changes if line.startswith("- ")])
            additions = [line[2:] for line in changes if line.startswith("+ ")]
            self.assertTrue(additions)
            for line in additions:
                self.assertTrue(line in ("#if !NATIVE_UFS_OBSERVATION_ONLY",
                                         "#if !NATIVE_UFS_OBSERVATION_ONLY || NATIVE_UFS_ENABLE_SM8550_LEGACY",
                                         "#endif") or line.startswith("#line "), line)

    def test_failed_install_preserves_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "board.toml").write_text('[kernel]\nstore_provider = "stub"\n')
            target = root / "libShengUfs.a"
            target.write_bytes(b"existing")
            with mock.patch.object(observation, "DEVICE", root), \
                 mock.patch.dict(os.environ, {"UNIXNU_DEVICE": str(root)}), \
                 mock.patch.object(sys, "argv", ["build", "--mode", "observation",
                                                 "--install-to", str(target)]), \
                 mock.patch.object(observation, "build", side_effect=ValueError("compile failed")):
                with self.assertRaisesRegex(ValueError, "compile failed"):
                    observation.main()
            self.assertEqual(target.read_bytes(), b"existing")

    def test_install_rejects_r64_provider(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            selected = root / "selected"
            selected.mkdir()
            (root / "board.toml").write_text('[kernel]\nstore_provider = "stub"\n')
            (selected / "board.toml").write_text('[kernel]\nstore_provider = "r64"\n')
            target = root / "libShengUfs.a"
            target.write_bytes(b"existing")
            with mock.patch.object(observation, "DEVICE", root), \
                 mock.patch.dict(os.environ, {"UNIXNU_DEVICE": str(selected)}), \
                 mock.patch.object(sys, "argv", ["build", "--mode", "observation",
                                                 "--install-to", str(target)]), \
                 mock.patch.object(observation, "build") as run:
                with self.assertRaisesRegex(ValueError, "requires the stub store provider"):
                    observation.main()
            run.assert_not_called()
            self.assertEqual(target.read_bytes(), b"existing")

    def test_default_install_requires_r64_provider(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "board.toml").write_text('[kernel]\nstore_provider = "r64"\n')
            target = root / "libShengUfs.a"
            target.write_bytes(b"existing")
            def built(output, mode, tree):
                self.assertEqual(mode, "default")
                archive = output / "libShengUfs.a"
                archive.write_bytes(b"r64")
                return archive, "digest"
            with mock.patch.object(observation, "DEVICE", root), \
                 mock.patch.dict(os.environ, {"UNIXNU_DEVICE": str(root)}), \
                 mock.patch.object(sys, "argv", ["build", "--mode", "default",
                                                 "--install-to", str(target)]), \
                 mock.patch.object(observation, "build", side_effect=built):
                observation.main()
            self.assertEqual(target.read_bytes(), b"r64")


class GeneratedRebuildGuards(unittest.TestCase):
    def run_rebuild(self, root, extra):
        args = ["--xnu-source", str(root / "xnu"), "--headers", str(root / "generated"),
                "--source", str(root / "source"), "--toolchain", str(root / "clang"),
                "--ar", str(root / "ar"), "--storage-headers", str(root / "storage"),
                "--include", str(root / "verified"), "--cflags=-DTEST_FLAG=1",
                "--output-dir", str(root / "output"), *extra]
        commands = []

        def fake_run(command, cwd, env):
            commands.append((command, cwd, env))
            if command[0] == str(root / "ar"):
                Path(command[2]).write_bytes(b"archive")

        with mock.patch.object(generated, "run_checked", side_effect=fake_run), \
             mock.patch.dict(os.environ, {"CCC_OVERRIDE_OPTIONS": "+-DOTHER=1",
                                         "CPATH": "/undeclared"}):
            result = generated.main(args)
        return result, commands

    def test_declared_inputs_and_hash_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            expected = hashlib.sha256(b"archive").hexdigest()
            result, commands = self.run_rebuild(root, ["--expect-sha256", expected])
            self.assertEqual(result, 0)
            command, cwd, env = commands[0]
            self.assertIn("--no-default-config", command)
            self.assertIn(str(root / "source/native/NativeUfs.cpp"), command)
            self.assertIn(str(root / "storage"), command)
            self.assertIn(str(root / "verified"), command)
            self.assertIn("-DTEST_FLAG=1", command)
            self.assertEqual(cwd, str(root / "generated/build/ios-obj/"
                                      "DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"))
            self.assertNotIn("CCC_OVERRIDE_OPTIONS", env)
            self.assertNotIn("CPATH", env)
            self.assertEqual(commands[1][0][0], str(root / "ar"))

    def test_default_archive_hash_is_enforced(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(ValueError, "archive SHA-256 mismatch"):
                self.run_rebuild(Path(tmp), [])

    def test_no_historical_paths_or_input_records(self):
        text = GENERATED_SCRIPT.read_text()
        self.assertNotIn("out/", text)
        self.assertNotIn("input-pins.json", text)
        self.assertNotIn("read_text(", text)


class ExplicitObjectRebuildGuards(unittest.TestCase):
    @staticmethod
    def load(name):
        path = SCRIPT.parent / f"rebuild-{name}-20261202.py"
        spec = importlib.util.spec_from_file_location(name, path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module

    def test_no_historical_paths_or_command_records(self):
        for name in ("ramblock-patched", "ramblock-bindings", "kernel-objects"):
            text = (SCRIPT.parent / f"rebuild-{name}-20261202.py").read_text()
            for forbidden in ("out/", ".cache", "commands.json", "compile-command.json"):
                self.assertNotIn(forbidden, text, name)

    def test_ramblock_inputs_environment_and_hash_gate(self):
        module = self.load("ramblock-patched")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "input"
            source.mkdir()
            for name in module.FILES:
                (source / name).write_bytes(b"patched")
            commands = []

            def run(command, **kwargs):
                commands.append((command, kwargs))
                if command[0] == str(root / "clang"):
                    Path(command[command.index("-o") + 1]).write_bytes(b"object")
                return subprocess.CompletedProcess(command, 0, stdout="")

            arguments = ["rebuild", "--xnu-source", str(root / "xnu"),
                         "--headers", str(root / "headers"), "--source", str(source),
                         "--patch", str(root / "patch"), "--patch-tool", str(root / "patch-tool"),
                         "--storage-headers", str(root / "storage"), "--toolchain", str(root / "clang"),
                         "--cflags=-fdebug-prefix-map={source}=/debug", "--output-dir", str(root / "out")]
            with mock.patch.object(module, "EXPECTED_SOURCE", hashlib.sha256(b"patched").hexdigest()), \
                 mock.patch.object(sys, "argv", arguments), mock.patch("subprocess.run", side_effect=run), \
                 mock.patch.dict(os.environ, {"CPATH": "/undeclared", "CCC_OVERRIDE_OPTIONS": "bad"}):
                with self.assertRaisesRegex(ValueError, "object SHA-256 mismatch"):
                    module.main()
            command, kwargs = commands[-1]
            self.assertIn("--no-default-config", command)
            self.assertIn(f"-fdebug-prefix-map={root / 'out/source'}=/debug", command)
            self.assertNotIn("CPATH", kwargs["env"])
            self.assertNotIn("CCC_OVERRIDE_OPTIONS", kwargs["env"])

    def test_kernel_includes_are_explicit_and_hashes_are_checked(self):
        module = self.load("kernel-objects")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            baseline = root / "baseline"
            cases = {}
            for name, (relative, _, _) in module.CASES.items():
                path = baseline / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"patched")
                cases[name] = (relative, hashlib.sha256(b"patched").hexdigest(),
                               hashlib.sha256(b"object").hexdigest())
            for name in ("exec.inc", "console.inc"):
                (root / name).write_bytes(name.encode())
            commands = []

            def run(command, **kwargs):
                commands.append(command)
                if command[0] == str(root / "clang"):
                    Path(command[command.index("-o") + 1]).write_bytes(b"object")
                return subprocess.CompletedProcess(command, 0, stdout="")

            arguments = ["rebuild", "--xnu-source", str(root / "xnu"),
                         "--baseline", str(baseline), "--headers", str(root / "headers"),
                         "--exec-patch", str(root / "exec.patch"), "--console-patch", str(root / "console.patch"),
                         "--patch-tool", str(root / "patch-tool"), "--exec-include", str(root / "exec.inc"),
                         "--exec-stock", str(root / "stock"), "--console-include", str(root / "console.inc"),
                         "--console-support", str(root / "support"), "--font-headers", str(root / "font"),
                         "--owner-header", str(root / "owner.h"), "--toolchain", str(root / "clang"),
                         "--output-dir", str(root / "out"),
                         "--expect-exec-sha256", cases["kern_exec"][2],
                         "--expect-console-sha256", cases["video_console"][2]]
            with mock.patch.object(module, "CASES", cases), mock.patch.object(sys, "argv", arguments), \
                 mock.patch("subprocess.run", side_effect=run):
                module.main()
            self.assertEqual((root / "out/kern_exec/source/bsd/kern/exec.inc").read_bytes(), b"exec.inc")
            self.assertEqual((root / "out/video_console/source/osfmk/console/console.inc").read_bytes(),
                             b"console.inc")
            self.assertEqual(sum("--no-default-config" in command for command in commands), 2)

    def test_bindings_declared_tools_and_hash_gates(self):
        module = self.load("ramblock-bindings")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "base"
            for name in ("scripts/build-virtio-mmio-bindings.py", "scripts/kernel_target.py",
                         "kits/XnuPrelink/native_prelink.py"):
                path = base / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("")
            (root / "native.o").write_bytes(b"native")
            (root / "audit.json").write_text("{}")
            commands = []

            def run(command, **kwargs):
                commands.append((command, kwargs))
                if command[0] == str(root / "ar"):
                    Path(command[2]).write_bytes(b"archive")
                else:
                    objects = Path(command[command.index("--directory") + 1])
                    (objects / "original-bindings.o").write_bytes(b"binding")
                return subprocess.CompletedProcess(command, 0, stdout="generated")

            arguments = ["rebuild", "--base", str(base), "--native-object", str(root / "native.o"),
                         "--audit", str(root / "audit.json"), "--toolchain", str(root / "clang"),
                         "--ar", str(root / "ar"), "--cxxfilt", str(root / "cxxfilt"),
                         "--output-dir", str(root / "out"),
                         "--expect-sha256", hashlib.sha256(b"binding").hexdigest(),
                         "--expect-archive-sha256", hashlib.sha256(b"archive").hexdigest()]
            with mock.patch.object(module, "NATIVE_SHA256", hashlib.sha256(b"native").hexdigest()), \
                 mock.patch.object(sys, "argv", arguments), mock.patch("subprocess.run", side_effect=run), \
                 mock.patch.dict(os.environ, {"CPATH": "/undeclared"}):
                module.main()
            self.assertIn("--no-default-config", (root / "out/bin/xcrun").read_text())
            self.assertNotIn("CPATH", commands[0][1]["env"])
            self.assertEqual(commands[1][0][0], str(root / "ar"))
            wrong = arguments + ["--expect-native-sha256", "0" * 64]
            with mock.patch.object(sys, "argv", wrong):
                with self.assertRaisesRegex(ValueError, "NativeRamBlock object SHA-256 mismatch"):
                    module.main()


if __name__ == "__main__":
    unittest.main()
