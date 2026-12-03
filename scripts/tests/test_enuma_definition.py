import importlib.util
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("definition", DEVICE / "scripts/build-enuma-definition.py")
definition = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(definition)


class DefinitionTests(unittest.TestCase):
    def test_profile_exposes_only_two_outputs(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        self.assertEqual(list(profile["nodes"]), ["definition"])
        self.assertEqual(profile["nodes"]["definition"]["outputs"], [
            "{out}/mach.development.bcm2837.unstripped.noctf",
            "{out}/kernel/kernel.macho",
        ])

    def test_pmgr_manifest_uses_private_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            device, feeds, out = root / "device", root / "feeds", root / "out"
            device.mkdir()
            feeds.mkdir()
            out.mkdir()
            (feeds / "marker").write_text("source")
            template = root / "pmgr.json"
            template.write_text(json.dumps({"donor": "/donor", "donor_sha256": "hash"}))
            headers = root / "headers"
            headers.mkdir()
            for name, _ in definition.HEADER_MANIFESTS:
                (headers / name).write_text("[]")
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "FEEDS", feeds), \
                    mock.patch.object(definition, "TEMPLATE", template), \
                    mock.patch.object(definition, "HEADER_SOURCE", headers), \
                    mock.patch.object(definition, "stage_source") as stage_source:
                overlay, output, inputs = definition.prepare_output(out)
            tree = output / definition.WORK / "tree"
            self.assertEqual(stage_source.call_args_list, [
                mock.call(tree, definition.LLVM_SOURCE, definition.LLVM_COMMIT, "llvm-project"),
                mock.call(tree, definition.LIBC_SOURCE, definition.LIBC_COMMIT, "Libc"),
            ])
            manifest = json.loads((tree / "build/sheng-platform-power/inputs.json").read_text())
            self.assertEqual(manifest, inputs)
            self.assertEqual(manifest["tree"], str(tree))
            self.assertEqual(manifest["donor"], "/donor")
            self.assertEqual((overlay / "board.toml").readlink(), device / "configs/enuma_observation.toml")
            self.assertEqual((output / "feeds/marker").read_text(), "source")
            for name, _ in definition.HEADER_MANIFESTS:
                self.assertEqual((tree / ".cache/sources" / name).read_bytes(),
                                 (headers / name).read_bytes())

    def test_environment_discards_inherited_linker_flags(self):
        with mock.patch.dict("os.environ", {"LDFLAGS_KERNEL_ONLY": "bad", "UNIFDEF": "bad"}):
            env = definition.environment()
        self.assertNotIn("LDFLAGS_KERNEL_ONLY", env)
        self.assertNotIn("UNIFDEF", env)

    def test_header_inputs_cover_all_manifest_blobs(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        inputs = profile["nodes"]["definition"]["inputs"]
        prefix = "inputs/enuma-core-ext/.cache/sources/"
        declared = {item["path"][len(prefix):]: item for item in inputs
                    if item.get("path", "").startswith(prefix)}
        expected = set()
        for name, _ in definition.HEADER_MANIFESTS:
            expected.add(name)
            for entry in json.loads((definition.HEADER_SOURCE / name).read_text()):
                if entry["type"] == "file" and entry["name"].endswith(".h"):
                    expected.add("verified-git-blobs/" + entry["sha"])
        self.assertEqual(len(expected), 29)
        self.assertEqual(set(declared), expected)
        for name in expected:
            self.assertEqual(declared[name]["kind"], "external")
            self.assertEqual(declared[name]["sha256"],
                             hashlib.sha256((definition.HEADER_SOURCE / name).read_bytes()).hexdigest())

    def test_offline_header_staging_and_both_wrapper_forms(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            tree = out / "tree"
            cache = tree / ".cache/sources"
            cache.mkdir(parents=True)
            (tree / ".cache/xnu-work/iokit/DriverKit").mkdir(parents=True)
            (tree / "scripts").mkdir()
            script = tree / "scripts/prepare-xnu-source.py"
            shutil.copyfile(definition.BASE / "scripts/prepare-xnu-source.py", script)
            for name, _ in definition.HEADER_MANIFESTS:
                shutil.copyfile(definition.HEADER_SOURCE / name, cache / name)
            wrapper = definition.python_wrapper(out, tree) / "python3"
            for command in (str(script), "scripts/prepare-xnu-source.py"):
                result = subprocess.run([str(wrapper), command], cwd=tree, text=True,
                                        capture_output=True, check=True)
                self.assertIn("Restored 0 omitted public headers", result.stdout)
            previous = os.getcwd()
            try:
                os.chdir(tree)
                with mock.patch("urllib.request.urlopen", side_effect=AssertionError("unexpected fetch")):
                    runpy.run_path(str(script), run_name="__main__")
            finally:
                os.chdir(previous)
            for manifest, directory in definition.HEADER_MANIFESTS:
                for entry in json.loads((cache / manifest).read_text()):
                    if entry["type"] == "file" and entry["name"].endswith(".h"):
                        target = tree / ".cache/xnu-work" / directory / entry["name"]
                        blob = definition.HEADER_SOURCE / "verified-git-blobs" / entry["sha"]
                        self.assertEqual(target.read_bytes(), blob.read_bytes())

    def test_missing_or_corrupt_blob_stops_before_fetch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "tree/.cache/sources"
            cache.mkdir(parents=True)
            source = root / "headers"
            (source / "verified-git-blobs").mkdir(parents=True)
            blob = "a" * 40
            for index, (name, _) in enumerate(definition.HEADER_MANIFESTS):
                entries = [{"name": "test.h", "type": "file", "sha": blob}] if index == 0 else []
                (cache / name).write_text(json.dumps(entries))
            with mock.patch.object(definition, "HEADER_SOURCE", source):
                with self.assertRaises(FileNotFoundError):
                    definition.stage_headers(root / "tree")
                (source / "verified-git-blobs" / blob).write_bytes(b"corrupt")
                with self.assertRaisesRegex(ValueError, "Git blob hash mismatch: test.h"):
                    definition.stage_headers(root / "tree")

    def test_source_inputs_are_pinned_by_tree_digest(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        official = runpy.run_path(str(definition.BASE / "scripts/linux/prepare-xnu.py"))
        for source, commit, constant in (
            (definition.LLVM_SOURCE, definition.LLVM_COMMIT, "LLVM_COMMIT"),
            (definition.LIBC_SOURCE, definition.LIBC_COMMIT, "LIBC_COMMIT"),
        ):
            with self.subTest(source=source):
                entries = [item for item in profile["nodes"]["definition"]["inputs"]
                           if item.get("path") == str(source)]
                self.assertEqual(len(entries), 1)
                self.assertEqual(entries[0]["kind"], "external")
                self.assertRegex(entries[0]["sha256"], r"^[0-9a-f]{64}$")
                self.assertEqual(commit, official[constant])

    def test_source_staging_and_rejections(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            env = definition.environment()
            fetch = runpy.run_path(str(definition.BASE / "scripts/linux/prepare-xnu.py"))["fetch"]
            key_spec = importlib.util.spec_from_file_location(
                "buildkit_key", DEVICE.parent.parent / "buildkit/bk/key.py"
            )
            buildkit_key = importlib.util.module_from_spec(key_spec)
            key_spec.loader.exec_module(buildkit_key)
            for name, relative, url, paths in (
                ("llvm-project", "compiler-rt/lib/profile/InstrProfiling.c",
                 "https://github.com/llvm/llvm-project",
                 ("compiler-rt/lib/profile", "compiler-rt/include/profile")),
                ("Libc", "include/stdio.h",
                 "https://github.com/apple-oss-distributions/Libc.git", ("include",)),
            ):
                with self.subTest(source=name):
                    source = root / name
                    source.mkdir()
                    subprocess.run(["git", "init", "-q", str(source)], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "config", "user.name", "test"], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "config", "user.email", "test@example.invalid"], env=env, check=True)
                    content = source / relative
                    content.parent.mkdir(parents=True)
                    content.write_text("source\n")
                    subprocess.run(["git", "-C", str(source), "add", "."], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "commit", "-qm", "fixture"], env=env, check=True)
                    commit = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"],
                                                     env=env, text=True).strip()
                    tree = root / "tree"
                    definition.stage_source(tree, source, commit, name)
                    staged = tree / ".cache/linux" / name
                    self.assertEqual((staged / relative).read_text(), "source\n")
                    self.assertEqual(subprocess.check_output(
                        ["git", "-C", str(staged), "rev-parse", "HEAD"], env=env, text=True
                    ).strip(), commit)
                    with mock.patch("subprocess.run", wraps=subprocess.run) as git:
                        fetch(staged, url, commit, *paths)
                    git.assert_called_once_with(
                        ["git", "-C", staged, "rev-parse", "HEAD"], capture_output=True, text=True
                    )
                    digest = buildkit_key.input_digest(source)
                    content.write_text("changed\n")
                    self.assertNotEqual(buildkit_key.input_digest(source), digest)
                    with self.assertRaisesRegex(ValueError, "checkout is not clean"):
                        definition.stage_source(root / "dirty", source, commit, name)
                    with self.assertRaisesRegex(ValueError, "expected"):
                        definition.stage_source(root / "wrong", source, "0" * 40, name)


if __name__ == "__main__":
    unittest.main()
