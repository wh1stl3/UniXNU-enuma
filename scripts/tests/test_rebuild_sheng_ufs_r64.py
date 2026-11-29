#!/usr/bin/env python3
"""Host-only checks of the r64 rebuild's input and closure guards."""

import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "rebuild-sheng-ufs-r64.py"
spec = importlib.util.spec_from_file_location("rebuild_sheng_ufs_r64", SCRIPT)
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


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


if __name__ == "__main__":
    unittest.main()
