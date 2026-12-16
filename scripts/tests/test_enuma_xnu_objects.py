import hashlib
import importlib.util
import io
import json
import os
from contextlib import redirect_stderr
from pathlib import Path
import re
import shutil
import subprocess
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

    def test_compile_records_and_commands_use_logical_paths(self):
        obj = self.objpath / "osfmk/DEVELOPMENT/second.o"
        record = Path(str(obj) + ".json")
        record.write_text(json.dumps({"directory": str(self.root),
                                      "arguments": [str(self.root / "source.c")]}))
        xnu.export_objects(self.objpath, self.output,
                           [{"argv": [str(self.root / "source.c")], "cwd": str(self.root)}],
                           ((self.root, "/__enuma_build__"),))
        with tarfile.open(self.output / "xnu-objects.tar") as archive:
            data = archive.extractfile("compile-records/osfmk/DEVELOPMENT/second.o.json").read()
        self.assertNotIn(str(self.root).encode(), data)
        self.assertIn(b"/__enuma_build__/source.c", data)
        manifest = (self.output / "objects.json").read_text()
        self.assertNotIn(str(self.root), manifest)
        self.assertIn("/__enuma_build__/source.c", manifest)
        temp = "/private/tmp/unit-a9bc12.s"
        self.assertEqual(xnu.logical_text(temp, ((Path("/private/tmp"), "/__enuma_tmp__"),)),
                         "/__enuma_tmp__/unit.s")

    def test_compile_record_normalizes_previous_work_root_temporary_file(self):
        record = self.objpath / "osfmk/DEVELOPMENT/second.o.json"
        record.write_text(json.dumps({"output": "/old/tmp/second-12ab34.s",
                                      "arguments": ["-o", "/old/tmp/second-12ab34.s"]}) + ",\n")
        xnu.export_objects(self.objpath, self.output, [],
                           ((self.root / "new/tmp", "/__enuma_tmp__"),))
        with tarfile.open(self.output / "xnu-objects.tar") as archive:
            data = archive.extractfile("compile-records/osfmk/DEVELOPMENT/second.o.json").read()
        self.assertNotIn(b"/old/tmp", data)
        self.assertEqual(data.count(b"/__enuma_tmp__/second.s"), 2)

    def test_workspace_reuses_complete_state_but_not_incomplete_state(self):
        family = self.root / "family"
        output = self.root / "private"
        output.mkdir()
        env = {"BK_INCREMENTAL_WORKSPACE": str(family)}
        with mock.patch.dict(os.environ, env, clear=True):
            first, state, previous = xnu.workspace(output)
            self.assertIsNone(previous)
            (first / "tree").mkdir()
            state.write_text(json.dumps({"status": "complete", "work": first.name,
                                         "source_digest": "old",
                                         "script_digest": xnu.sha256(Path(xnu.__file__))}))
            second, _, previous = xnu.workspace(output)
            self.assertEqual(first, second)
            self.assertEqual(previous, "old")
            third, _, previous = xnu.workspace(output)
            self.assertEqual(second, third)
            self.assertFalse((third / "tree").exists())
            self.assertIsNone(previous)

    def test_unchanged_generated_files_keep_mtime(self):
        tree = self.root / "tree"
        sdk = tree / ".cache/fakeroot"
        sdk.mkdir(parents=True)
        generated = sdk / "header.h"
        generated.write_text("unchanged")
        os.utime(generated, ns=(1_000_000_000, 1_000_000_000))
        records = xnu.preserve_generated_times(tree)
        generated.write_text("unchanged")
        xnu.restore_unchanged_times(tree, records)
        self.assertEqual(generated.stat().st_mtime_ns, 1_000_000_000)
        generated.write_text("changed")
        xnu.restore_unchanged_times(tree, records)
        self.assertGreater(generated.stat().st_mtime_ns, 1_000_000_000)

    def test_command_failure_reports_first_compiler_error(self):
        log = self.root / "build.log"
        log.write_bytes(b"source.c:9:10: fatal error: missing.h not found\n")
        with self.assertRaisesRegex(RuntimeError, "source.c:9:10: fatal error"):
            xnu.check_log(log, 0, 1)
        log.write_bytes(b"no diagnostic\n")
        with self.assertRaisesRegex(RuntimeError, "command exited 2"):
            xnu.check_log(log, 0, 2)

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

    def test_vm_tests_sanitizer_path_omits_work_tree(self):
        for tree in (Path("/private/tree"), Path("/private/deeper/work/tree")):
            with self.subTest(tree=tree):
                self.assertIn(
                    f"vm_tests.o_CFLAGS_ADD=-O0 -g "
                    f"-fsanitize-undefined-strip-path-components={len(tree.parts)}",
                    xnu.make_arguments(tree),
                )

    @unittest.skipUnless(Path("/opt/unixnu-linux/llvm/bin/clang").is_file(),
                         "pinned XNU compiler is unavailable")
    def test_sanitizer_locations_are_identical_at_different_tree_depths(self):
        modules = []
        for tree in (Path("/private/tree"), Path("/private/deeper/work/tree")):
            flags = next(arg for arg in xnu.make_arguments(tree)
                         if arg.startswith("vm_tests.o_CFLAGS_ADD=")).split("=", 1)[1].split()
            source = tree / ".cache/xnu-work/osfmk/vm/vm_tests.c"
            result = subprocess.run(
                ["/opt/unixnu-linux/llvm/bin/clang", "-target", "arm64-apple-ios17.0",
                 "-fsanitize=signed-integer-overflow", f"-ffile-prefix-map={tree}=/__enuma_build__",
                 *flags, "-S", "-emit-llvm", "-xc", "-", "-o", "-"],
                input=f'#line 10 "{source}"\nint f(int x) {{ return x + 1; }}\n',
                text=True, capture_output=True, check=True,
            )
            self.assertIn('.cache/xnu-work/osfmk/vm/vm_tests.c', result.stdout)
            self.assertNotIn(str(tree), result.stdout)
            self.assertIn("__ubsan_handle_add_overflow", result.stdout)
            modules.append(result.stdout)
        self.assertEqual(*modules)

    @unittest.skipUnless(os.environ.get("ENUMA_VM_TEST_TREES"),
                         "two generated XNU trees are required")
    def test_real_vm_tests_object_in_two_trees(self):
        trees = [Path(path) for path in json.loads(os.environ["ENUMA_VM_TEST_TREES"])]
        self.assertEqual(len(trees), 2)
        sources = [tree / ".cache/xnu-work/osfmk/vm/vm_tests.c" for tree in trees]
        self.assertEqual(sources[0].read_bytes(), sources[1].read_bytes())
        objects = []
        with tempfile.TemporaryDirectory(prefix="vm-make-compare-", dir=DEVICE / "out") as tmp:
            for index, tree in enumerate(trees):
                component = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
                work = Path(tmp) / str(index)
                work.mkdir()
                (work / "meta_features.h").symlink_to(component / "meta_features.h")
                env = xnu.make_environment(tree)
                env["PATH"] = f"{xnu.TOOL}/CommandLineTools/usr/bin:{xnu.TOOL}/bin:/usr/local/bin:/usr/bin:/bin"
                env["SOURCE"] = str(tree / ".cache/xnu-work/osfmk") + "/"
                env["RELATIVE_SOURCE_PATH"] = "osfmk"
                args = xnu.make_arguments(tree)
                flags = next(i for i, arg in enumerate(args) if arg.startswith("CFLAGS_EXTRA="))
                args[flags] += " -I" + str(component)
                subprocess.run(["/usr/bin/make", "-f", str(component / "Makefile"),
                                "vm_tests.o", *args], cwd=work, env=env, capture_output=True,
                               check=True)
                record = json.loads((work / "vm_tests.o.json").read_text().rstrip().rstrip(","))
                self.assertIn("-fsanitize=signed-integer-overflow", record["arguments"])
                obj = work / "vm_tests.o"
                raw = obj.read_bytes()
                self.assertIn(b".cache/xnu-work/osfmk/vm/vm_tests.c", raw)
                self.assertNotIn(str(tree).encode(), raw)
                self.assertIn(b"___ubsan_handle_add_overflow_minimal", raw)
                self.assertIn(b"___ubsan_handle_mul_overflow_minimal", raw)
                subprocess.run(["/usr/bin/llvm-strip", "-S", str(obj)], check=True)
                objects.append((raw, obj.read_bytes()))
        self.assertEqual(*objects)

    def test_xnu_version_stamp_is_fixed_and_declared(self):
        env = xnu.build_environment(self.root / "work")
        make_env = xnu.make_environment(self.root / "work/tree")
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        for value in (env, make_env):
            self.assertEqual(value["KERNEL_BUILD_DATE"], profile["parameters"]["kernel_build_date"])
            self.assertEqual(value["KERNEL_BUILD_OBJROOT"], profile["parameters"]["kernel_build_objroot"])
            self.assertEqual(value["TZ"], "UTC")

    @unittest.skipUnless(os.environ.get("ENUMA_R4_ROOT"), "explicit real-build output root required")
    def test_real_incremental_node(self):
        from bk.pipeline import build

        root = Path(tempfile.mkdtemp(prefix="enuma-r4-", dir=os.environ["ENUMA_R4_ROOT"]))
        print(f"R4_ROOT={root}", flush=True)
        source = root / "xnu-source"
        shutil.copytree(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"), source, symlinks=True)
        profile_data = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        profile_data["root"] = str(DEVICE)
        profile_data["source_trees"]["xnu"]["path"] = str(source)
        profile = root / "profile.json"
        profile.write_text(json.dumps(profile_data))
        environment = json.loads((DEVICE / "profiles/enuma/environment.json").read_text())

        def run(label, enabled=True):
            work = Path(tempfile.mkdtemp(prefix=label + "-", dir=root)) / "work"
            done, executed, keys = build(profile, "", work, root / "cache", to="xnu-objects",
                                         cache_enabled=enabled, environment=environment)
            print(json.dumps({"case": label, "hits": 1 - len(executed),
                              "misses": len(executed), "key": keys["xnu-objects"]}), flush=True)
            return done["xnu-objects"], executed

        def hashes(paths):
            return [xnu.sha256(path) for path in paths]

        def object_times():
            state_path, = (root / "cache/incremental/xnu-objects").glob("*/state.json")
            state = json.loads(state_path.read_text())
            objroot = (state_path.parent / state["work"] /
                       "tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837")
            return {str(path.relative_to(objroot)): path.stat().st_mtime_ns
                    for path in objroot.rglob("*")
                    if path.is_file() and path.suffix in (".o", ".cpo")}

        first, executed = run("first")
        self.assertEqual(executed, ["xnu-objects"])
        before = object_times()
        warm, executed = run("warm")
        self.assertEqual(executed, [])
        self.assertEqual(hashes(first), hashes(warm))
        cold, executed = run("cold-off", False)
        self.assertEqual(executed, ["xnu-objects"])
        self.assertEqual(hashes(first), hashes(cold))

        stripped = []
        for number, archive_path in enumerate((first[0], cold[0])):
            dest = root / f"stripped-{number}"
            dest.mkdir()
            names = []
            with tarfile.open(archive_path) as archive:
                for member in archive:
                    if member.isfile() and member.name.startswith("compile-records/"):
                        data = archive.extractfile(member).read()
                        self.assertNotIn(str(root).encode(), data)
                        self.assertNotIn(str(xnu.TOOL).encode(), data)
                    if member.isfile() and member.name.startswith("objects/"):
                        name = member.name.removeprefix("objects/")
                        path = dest / name
                        path.parent.mkdir(parents=True, exist_ok=True)
                        with archive.extractfile(member) as source_file, path.open("wb") as target:
                            shutil.copyfileobj(source_file, target)
                        names.append(name)
            for index in range(0, len(names), 100):
                subprocess.run(["/usr/bin/llvm-strip", "-S",
                                *(str(dest / name) for name in names[index:index + 100])],
                               check=True, capture_output=True)
            stripped.append({name: xnu.sha256(dest / name) for name in names})
        self.assertEqual(stripped[0], stripped[1])

        unit = source / "osfmk/vm/vm_tests.c"
        unit.write_bytes(b"\n" + unit.read_bytes())
        changed, executed = run("changed")
        self.assertEqual(executed, ["xnu-objects"])
        after = object_times()
        modified = sorted(name for name, mtime in after.items() if before.get(name) != mtime)
        before_manifest = json.loads(first[2].read_text())
        after_manifest = json.loads(changed[2].read_text())
        old = {item["path"]: item["sha256"] for item in before_manifest["objects"]}
        byte_changes = [item["path"] for item in after_manifest["objects"]
                        if old[item["path"]] != item["sha256"]]
        log = changed[0].parent / "build.log"
        compiled = []
        with log.open(errors="replace") as stream:
            for line in stream:
                match = re.search(r"\b(?:CC|C\+\+|AS)\s+([A-Za-z0-9_+.\-]+\.(?:o|cpo))\b", line)
                if match:
                    compiled.append(match.group(1))
        report = root / "rebuild-list.json"
        report.write_text(json.dumps({"compiled": compiled, "modified": modified,
                                      "byte_changes": byte_changes}, indent=2) + "\n")
        print(json.dumps({"compiled_count": len(compiled), "compiled": compiled[:30],
                          "modified_count": len(modified), "byte_changes": byte_changes,
                          "report": str(report), "log": str(log)}), flush=True)
        self.assertEqual(compiled, ["vm_tests.o"])
        self.assertEqual(byte_changes, ["objects/osfmk/DEVELOPMENT/vm_tests.o"])
        changed_cold, executed = run("changed-cold-off", False)
        self.assertEqual(executed, ["xnu-objects"])
        self.assertEqual(hashes(changed), hashes(changed_cold))

    def test_object_cache_environment_preserves_path_and_wraps_cross_clang(self):
        tree = self.root / "work/tree"
        with mock.patch.dict(os.environ, {
            "PATH": "/tmp/.bk-ccache/xnu-objects:/usr/bin",
            "BK_OBJECT_CACHE_WRAPPER": "/usr/bin/ccache",
        }, clear=True):
            env = xnu.build_environment(self.root / "work")
            make_env = xnu.make_environment(tree)
        self.assertTrue(env["PATH"].startswith("/tmp/.bk-ccache/xnu-objects:/usr/bin:"))
        shim = Path(make_env["CROSS_CLANG"])
        self.assertTrue(shim.is_file())
        self.assertNotIn(" ", make_env["CROSS_CLANG"])
        self.assertTrue(os.access(shim, os.X_OK))
        shim_text = shim.read_text(encoding="utf-8")
        self.assertTrue(shim_text.startswith("#!/usr/bin/env python3\n"))
        self.assertEqual(make_env["CCACHE_BASEDIR"], str(tree))
        self.assertEqual(make_env["HOST_CC"], f"{xnu.TOOL}/CommandLineTools/usr/bin/xnu-host-cc")
        self.assertEqual(make_env["CCC_OVERRIDE_OPTIONS"],
                         "# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global")

        with mock.patch.dict(os.environ, {
            "BK_OBJECT_CACHE_WRAPPER": "/usr/bin/ccache",
            "CCACHE_BASEDIR": "/custom/basedir",
        }, clear=True):
            preserved_env = xnu.make_environment(tree)
        self.assertEqual(preserved_env["CCACHE_BASEDIR"], "/custom/basedir")

    def test_cross_clang_shim_handles_mj_whitelist_and_ccache(self):
        fake_tool = self.root / "tool"
        mock_clang = fake_tool / "llvm/bin/clang"
        mock_clang.parent.mkdir(parents=True)
        clang_log = self.root / "clang.log"
        ccache_log = self.root / "ccache.log"
        mock_clang.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            f"with open({str(clang_log)!r}, 'a', encoding='utf-8') as f:\n"
            "    f.write(json.dumps(sys.argv[1:]) + '\\n')\n",
            encoding="utf-8",
        )
        mock_clang.chmod(0o755)

        mock_ccache = self.root / "mock-ccache"
        mock_ccache.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            f"with open({str(ccache_log)!r}, 'a', encoding='utf-8') as f:\n"
            "    f.write(json.dumps(sys.argv[1:]) + '\\n')\n"
            "sys.exit(int(os.environ.get('MOCK_CCACHE_RC', '0')))\n",
            encoding="utf-8",
        )
        mock_ccache.chmod(0o755)

        tree = self.root / "shim-tree"
        with mock.patch.object(xnu, "TOOL", fake_tool), mock.patch.dict(os.environ, {
            "BK_OBJECT_CACHE_WRAPPER": str(mock_ccache),
        }, clear=True):
            make_env = xnu.make_environment(tree)
        shim = make_env["CROSS_CLANG"]
        workdir = self.root / "cwd"
        workdir.mkdir()

        # 1. Whitelist -MJ: invokes clang directly with -MJ preserved, skips ccache.
        wl_mj = workdir / "sub/IOPlatformExpert.cpo.json"
        res = subprocess.run(
            [shim, "-target", "arm64-apple-ios17.0", "-MJ", str(wl_mj),
             "-c", "IOPlatformExpert.cpp", "-o", "IOPlatformExpert.cpo"],
            cwd=workdir, check=False,
        )
        self.assertEqual(res.returncode, 0)
        self.assertFalse(ccache_log.exists())
        clang_calls = [json.loads(line) for line in clang_log.read_text(encoding="utf-8").splitlines()]
        self.assertEqual(len(clang_calls), 1)
        self.assertIn("-MJ", clang_calls[0])
        self.assertIn(str(wl_mj), clang_calls[0])

        # 2. Non-whitelist -MJ: strips -MJ, invokes ccache, writes compile record on rc=0.
        foo_mj = workdir / "nested/foo.o.json"
        res = subprocess.run(
            [shim, "-target", "arm64-apple-ios17.0", "-I", "inc",
             "-MJ", str(foo_mj), "-c", "src/foo.c", "-o", "foo.o"],
            cwd=workdir, check=False,
        )
        self.assertEqual(res.returncode, 0)
        self.assertEqual(len(clang_log.read_text(encoding="utf-8").splitlines()), 1)
        ccache_calls = [json.loads(line) for line in ccache_log.read_text(encoding="utf-8").splitlines()]
        self.assertEqual(len(ccache_calls), 1)
        self.assertEqual(ccache_calls[0][0], str(mock_clang))
        self.assertNotIn("-MJ", ccache_calls[0])
        self.assertNotIn(str(foo_mj), ccache_calls[0])
        record_text = foo_mj.read_text(encoding="utf-8")
        self.assertTrue(record_text.endswith("\n"))
        record = json.loads(record_text.rstrip().removesuffix(","))
        self.assertEqual(record["directory"], str(workdir))
        self.assertEqual(record["file"], "src/foo.c")
        self.assertEqual(record["output"], "foo.o")
        self.assertEqual(record["arguments"], ccache_calls[0])

        # 3. Joined -MJ<file> non-whitelist failure does not write record.
        bar_mj = workdir / "bar.o.json"
        fail_env = dict(os.environ, MOCK_CCACHE_RC="2")
        res = subprocess.run(
            [shim, f"-MJ{bar_mj}", "-c", "bar.c", "-o", "bar.o"],
            cwd=workdir, env=fail_env, check=False,
        )
        self.assertEqual(res.returncode, 2)
        self.assertFalse(bar_mj.exists())

        # 4. No -MJ: execs ccache directly.
        res = subprocess.run(
            [shim, "-c", "plain.c", "-o", "plain.o"],
            cwd=workdir, check=False,
        )
        self.assertEqual(res.returncode, 0)
        ccache_calls = [json.loads(line) for line in ccache_log.read_text(encoding="utf-8").splitlines()]
        self.assertEqual(ccache_calls[-1], [str(mock_clang), "-c", "plain.c", "-o", "plain.o"])

    def test_make_environment_without_object_cache_wrapper_leaves_cross_clang_unwrapped(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            env = xnu.build_environment(self.root / "work")
            make_env = xnu.make_environment(self.root / "work/tree")
        self.assertEqual(env["PATH"],
                         f"{xnu.TOOL}/CommandLineTools/usr/bin:{xnu.TOOL}/bin:/usr/local/bin:/usr/bin:/bin")
        self.assertEqual(make_env["CROSS_CLANG"], f"{xnu.TOOL}/llvm/bin/clang")
        self.assertEqual(make_env["HOST_CC"], f"{xnu.TOOL}/CommandLineTools/usr/bin/xnu-host-cc")
        self.assertNotIn("CCACHE_BASEDIR", make_env)


if __name__ == "__main__":
    unittest.main()
