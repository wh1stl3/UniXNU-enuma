import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "prepare-enuma-core-kernel-inputs-20261202.py"
spec = importlib.util.spec_from_file_location("core_kernel_inputs", SCRIPT)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class CoreKernelInputsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.device = Path(self.temp.name) / "device"
        (self.device / "inputs").mkdir(parents=True)
        store = self.device.parent / "external/enuma-core-ext"
        store.mkdir(parents=True)
        (self.device / "inputs/enuma-core-ext").symlink_to(store, target_is_directory=True)
        (self.device / "profiles/enuma-core").mkdir(parents=True)
        self.data = {name: (name + "\n").encode() for name in module.trace.BLOBS}
        self.blobs = {name: hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()
                      for name, raw in self.data.items()}
        self.entries = [
            {"path": str(module.PREFIX / name), "kind": "external",
             "sha256": hashlib.sha256(raw).hexdigest()}
            for name, raw in self.data.items()
        ]
        self.write_profile()
        self.patcher = mock.patch.object(module.trace, "BLOBS", self.blobs)
        self.patcher.start()
        self.addCleanup(self.patcher.stop)

    def write_profile(self):
        (self.device / "profiles/enuma-core/profile.json").write_text(json.dumps(
            {"nodes": {"kernel-objects": {"inputs": self.entries}}}))

    def git(self, command, text=False):
        if "rev-parse" in command:
            return self.blobs[command[-1].split("/")[-1]] + "\n"
        return self.data[next(name for name, blob in self.blobs.items() if blob == command[-1])]

    def test_prepares_and_reuses_without_git(self):
        with mock.patch.object(subprocess, "check_output", side_effect=self.git):
            self.assertEqual(module.prepare(self.device, self.device / "repo"), 5)
        with mock.patch.object(subprocess, "check_output", side_effect=AssertionError("git read")):
            self.assertEqual(module.prepare(self.device, self.device / "missing"), 5)

    def test_bad_revision_does_not_write(self):
        with mock.patch.object(subprocess, "check_output", return_value="0" * 40):
            with self.assertRaisesRegex(ValueError, "source revision mismatch"):
                module.prepare(self.device, self.device / "repo")
        self.assertFalse((self.device.parent / "external/enuma-core-ext/sheng-21H461").exists())

    def test_bad_existing_blob_is_not_overwritten(self):
        with mock.patch.object(subprocess, "check_output", side_effect=self.git):
            module.prepare(self.device, self.device / "repo")
        target = self.device.parent / "external/enuma-core-ext/sheng-21H461" / next(iter(self.data))
        target.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "source digest mismatch"):
            module.prepare(self.device, self.device / "repo")
        self.assertEqual(target.read_bytes(), b"keep")

    def test_incomplete_declarations_are_rejected(self):
        self.entries.pop()
        self.write_profile()
        with self.assertRaisesRegex(ValueError, "exactly the five"):
            module.prepare(self.device, self.device / "repo")

    def test_foreign_store_link_is_rejected(self):
        link = self.device / "inputs/enuma-core-ext"
        link.unlink()
        old_store = self.device / "out/enuma-core-ext"
        old_store.mkdir(parents=True)
        link.symlink_to(old_store, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "store is not prepared"):
            module.prepare(self.device, self.device / "repo")

    @unittest.skipUnless(Path("/usr/bin/patch").is_file(), "requires GNU patch")
    def test_trace_stage_accepts_only_pinned_raw_sources(self):
        sources = {
            "BootProcessProbe.c": b"struct proc;\nchar boot_process_rows\n",
            "BootUiTraceProbe.c": (
                b"static int read_user(void) {return 0;}\nstatic void lookup_peer(void) {}\n"
                b"   e->pc=1;\n  }\n"
                b"static void bt_kernel_stack(void) {\n"
                b" if(!thread->kernel_stack)return;\n"
                b" uint64_t fp=state->machine.ss.fp;out[0]=state->machine.ss.lr;\n"
                b" fp+16<=high;\n}\n#define BT_ROLES\n"),
            "BootUiTraceCore.h": b"#ifndef CORE\n// Exact integer encoding\n",
            "BootUiTraceDetails.h": b"#ifndef DETAILS\nstatic char bt_role_char\n",
            "BootProgress.c": b"static void px_text(void) {\nunsigned bits=glyph;\n}\n",
        }
        blobs = {name: hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()
                 for name, raw in sources.items()}
        source = self.device / "source"
        source.mkdir()
        for name, raw in sources.items():
            (source / name).write_bytes(raw)
        out = self.device / "generated"
        out.mkdir()

        def need(ok, text):
            if not ok:
                raise ValueError(text)

        def one(text, before, after):
            need(text.count(before) == 1, before)
            return text.replace(before, after)

        node_path = SCRIPT.parent / "enuma-core-node-20261202.py"
        node_spec = importlib.util.spec_from_file_location("core_trace_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        trace = node.trace_stage(self.device)
        with mock.patch.object(trace, "BLOBS", blobs):
            trace.stage(self.device, out, need, one, source)
            self.assertIn("return glyph;", (out / "sheng-pixels.inc").read_text())
            (source / "BootUiTraceCore.h").write_bytes(b"bad")
            with self.assertRaisesRegex(ValueError, "source drift"):
                trace.stage(self.device, out, need, one, source)

    @unittest.skipUnless(Path("/usr/bin/patch").is_file(), "requires GNU patch")
    def test_exec_patches_reconstruct_the_pinned_includes(self):
        node_path = SCRIPT.parent / "enuma-core-node-20261202.py"
        node_spec = importlib.util.spec_from_file_location("core_node_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        package = self.device / "package"
        package.mkdir()
        for name in (*node.EXEC_PATCHED, *node.EXEC_STOCK):
            shutil.copyfile(module.DEVICE / "package" / name, package / name)
        patch = self.device / "patches/isolated/enuma-core-exec-includes-20261202.patch"
        patch.parent.mkdir(parents=True)
        shutil.copyfile(module.DEVICE / "patches/isolated" / patch.name, patch)
        offline = self.device / "offline"
        original = offline / "xnu-b7545ced/bsd/kern/kern_exec_internal.h"
        original.parent.mkdir(parents=True)
        original.write_bytes(b"header")
        work = self.device / "work"
        work.mkdir()
        with mock.patch.object(node, "DEVICE", self.device), \
                mock.patch.object(node, "XNU_SOURCE", offline / "xnu-b7545ced"):
            patched, stock = node.exec_inputs(work)
        self.assertEqual((stock / "kern_exec_internal.h").read_bytes(), b"header")
        self.assertEqual((stock / "EnumaIpc.inc").read_bytes(),
                         (patched / "EnumaIpc.inc").read_bytes())

    @unittest.skipUnless(Path("/usr/bin/patch").is_file(), "requires GNU patch")
    def test_renderer_patch_reconstructs_the_pinned_include(self):
        source = module.DEVICE / "candidates/bootprogress-20261125/renderer.inc"
        target = self.device / "renderer.inc"
        shutil.copyfile(source, target)
        patch = module.DEVICE / "patches/isolated/enuma-core-renderer-20261202.patch"
        subprocess.run(["/usr/bin/patch", "--fuzz=0", "-p1", "-i", str(patch)],
                       cwd=self.device, check=True)
        self.assertEqual(hashlib.sha256(target.read_bytes()).hexdigest(),
                         "8a7017e479e96357b48d89a1de3c0c9b73de2c2b793d94698cf107213320797a")

    def test_display_page_generator_reconstructs_the_pinned_include(self):
        directory = module.DEVICE / "candidates/bootprogress-legacy-open-20261126"
        page_spec = importlib.util.spec_from_file_location("legacy_display_page", directory / "build.py")
        page = importlib.util.module_from_spec(page_spec)
        page_spec.loader.exec_module(page)
        original = module.DEVICE / "candidates/bootprogress-display-events-20261126/display-page.inc"
        result = page.display_page(original.read_text()).encode()
        self.assertEqual(hashlib.sha256(result).hexdigest(),
                         "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774")

    @unittest.skipUnless(Path("/usr/bin/patch").is_file() and
                         (module.DEVICE / "inputs/enuma-core-ext/sheng-21H461").is_dir(),
                         "requires GNU patch and prepared source blobs")
    def test_console_staging_reconstructs_all_pinned_includes(self):
        node_path = SCRIPT.parent / "enuma-core-node-20261202.py"
        node_spec = importlib.util.spec_from_file_location("core_console_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        result = node.console_inputs(self.device)
        self.assertEqual({name for name in node.CONSOLE_GENERATED},
                         {path.name for path in result.iterdir() if path.is_file()} -
                         {"sheng-reference-pixels.inc"})

    @unittest.skipUnless(
        (module.DEVICE.parent.parent / "UniXNU/scripts/build-xnu-4k-baseline.sh").is_file(),
        "requires pinned UniXNU source")
    def test_official_owner_header_matches_the_historical_bytes(self):
        node_path = SCRIPT.parent / "enuma-core-node-20261202.py"
        node_spec = importlib.util.spec_from_file_location("core_owner_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        header = node.owner_header(self.device)
        self.assertEqual(hashlib.sha256(header.read_bytes()).hexdigest(),
                         "eb84a4f930f092498af381f6d0ee79781a85c27a802f656c2135808914a48f13")

    def test_core_run_wraps_only_compilers_when_object_cache_wrapper_is_set(self):
        node_path = SCRIPT.parent / "enuma-core-node-20261202.py"
        node_spec = importlib.util.spec_from_file_location("core_run_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        with mock.patch.dict(node.os.environ, {"BK_OBJECT_CACHE_WRAPPER": "/usr/bin/ccache"}, clear=True), \
             mock.patch.object(node.subprocess, "run") as run_mock:
            node.run(["/opt/unixnu-linux/llvm/bin/clang-24", "-c", "a.c"])
            node.run(["/usr/bin/llvm-ar", "rcsD", "lib.a", "a.o"])
        self.assertEqual(run_mock.call_args_list[0].args[0],
                         ["/usr/bin/ccache", "/opt/unixnu-linux/llvm/bin/clang-24", "-c", "a.c"])
        self.assertEqual(run_mock.call_args_list[1].args[0],
                         ["/usr/bin/llvm-ar", "rcsD", "lib.a", "a.o"])


if __name__ == "__main__":
    unittest.main()
