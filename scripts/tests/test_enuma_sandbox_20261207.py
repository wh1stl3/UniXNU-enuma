import importlib.util
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SCRIPT = DEVICE / "scripts/enuma-sandbox-20261207.py"
SPEC = importlib.util.spec_from_file_location("enuma_sandbox", SCRIPT)
sandbox = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sandbox)


class SandboxTests(unittest.TestCase):
    def test_wraps_dependencies_and_leaves_unselected_nodes_alone(self):
        config = {"nodes": {
            "base": {"inputs": [], "command": ["base"]},
            "leaf": {"inputs": [{"node": "base"}], "command": ["leaf", "{node:base}"]},
            "other": {"inputs": [], "command": ["other"]},
        }}
        sandbox.wrapped(config, Path("/profile.json"), ["leaf"], {"inputs": [], "masks": []})
        self.assertEqual(config["nodes"]["other"]["command"], ["other"])
        self.assertIn("{node:base}", config["nodes"]["leaf"]["command"])
        self.assertIn("--generated", config["nodes"]["leaf"]["command"])
        leaf = config["nodes"]["leaf"]["command"]
        self.assertNotIn("{node:", leaf[leaf.index("--spec") + 1])
        self.assertEqual(config["nodes"]["base"]["inputs"][-1]["path"], str(SCRIPT))

    def test_runtime_is_added_to_wrapped_node_and_spec(self):
        config = {"nodes": {"base": {"inputs": [], "command": ["base"]}}}
        runtime = {"inputs": [{"path": "/runtime", "sha256": "0" * 64, "kind": "external"}],
                   "masks": ["/runtime/site-packages"], "devices": ["/dev/null"]}
        sandbox.wrapped(config, Path("/profile.json"), ["base"], runtime)
        node = config["nodes"]["base"]
        self.assertIn(runtime["inputs"][0], node["inputs"])
        self.assertIn("/runtime/site-packages", node["command"])
        self.assertIn("/dev/null", node["command"])
        self.assertIn("/runtime", node["command"][node["command"].index("--spec") + 1])

    def test_undeclared_executable_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "not declared"):
            sandbox.executable([sys.executable], Path("/"), [])

    def test_subset_has_required_size_and_generated_targets(self):
        path = DEVICE / "scripts/enuma-sandbox-subset-20261207.py"
        spec = importlib.util.spec_from_file_location("enuma_sandbox_subset", path)
        subset = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(subset)
        self.assertEqual(len(subset.TARGETS), len(set(subset.TARGETS)))
        self.assertGreaterEqual(len(subset.TARGETS) + 4, 30)
        self.assertLessEqual(len(subset.TARGETS) + 4, 50)
        self.assertIn("mach_vm_server.o", subset.TARGETS)
        self.assertIn("alternate_debugger.o", subset.TARGETS)

    @unittest.skipUnless(sys.platform == "linux" and os.geteuid() == 0,
                         "requires Linux namespace and mount privileges")
    def test_namespace_hides_undeclared_files_and_readonly_inputs(self):
        with tempfile.TemporaryDirectory(prefix="sandbox-source-", dir=DEVICE / "out") as source, \
                tempfile.TemporaryDirectory(prefix="sandbox-test-", dir="/var/tmp") as temp:
            root = Path(temp)
            output = root / "output"
            home = root / "home"
            tmp = root / "tmp"
            for directory in (output, home, tmp):
                directory.mkdir()
            declared = Path(source) / "declared"
            hidden = root / "hidden"
            visible_dir = root / "visible-dir"
            visible_dir.mkdir()
            masked_dir = visible_dir / "masked"
            masked_dir.mkdir()
            (masked_dir / "secret").write_text("masked")
            (visible_dir / "visible").write_text("visible")
            config = tmp / "git.config"
            declared.write_text("input")
            hidden.write_text("secret")
            config.write_text("")
            profile = root / "profile.json"
            paths = [declared, visible_dir, Path("/bin/sh"),
                     Path("/bin/bash"), Path("/lib/x86_64-linux-gnu/libtinfo.so.6"),
                     Path("/lib64/ld-linux-x86-64.so.2"),
                     Path("/lib/x86_64-linux-gnu/libc.so.6")]
            profile.write_text(json.dumps({"root": ".", "nodes": {"test": {
                "inputs": [{"path": str(path), "kind": "external"} for path in paths]}}}))
            env = {"HOME": str(home), "TMPDIR": str(tmp), "GIT_CONFIG_GLOBAL": str(config),
                   "PATH": "/usr/bin:/bin", "LC_ALL": "C"}
            shell = ('set -e; test -L /bin/sh; test -r "$1"; test ! -e "$2"; '
                     'test -r "$4/visible"; test ! -e "$4/masked/secret"; '
                     'test ! -e /proc/self/mounts; test -c /dev/null; : > /dev/null; '
                     'if ( : > "$1" ) 2>/dev/null; then exit 9; fi; '
                     'if ( : < "$2" ) 2>/dev/null; then exit 10; fi; '
                     'if /bin/bash -c ": > /dev/tcp/127.0.0.1/$5" 2>/dev/null; then exit 11; fi; '
                     'printf ok > "$3"')
            with socket.socket() as listener:
                listener.bind(("127.0.0.1", 0))
                listener.listen()
                port = listener.getsockname()[1]
                with socket.create_connection(("127.0.0.1", port)):
                    connection, _ = listener.accept()
                    connection.close()
                result = subprocess.run([sys.executable, "-B", str(SCRIPT), "run",
                                         "--profile", str(profile), "--node", "test",
                                         "--out", str(output), "--mask", str(masked_dir),
                                         "--device", "/dev/null",
                                         "--", "/bin/sh", "-c",
                                         shell, "sandbox-test", str(declared), str(hidden),
                                         str(output / "result"), str(visible_dir), str(port)],
                                        env=env, capture_output=True,
                                        text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((output / "result").read_text(), "ok")
            self.assertEqual(declared.read_text(), "input")
            staged = list(root.glob(".sandbox-inputs-*/mnt/d/**/declared"))
            self.assertEqual(len(staged), 1)
            self.assertEqual(staged[0].read_text(), "input")
            self.assertEqual(staged[0].stat().st_uid, 0)
            missing = root / "missing"
            profile.write_text(json.dumps({"root": ".", "nodes": {"test": {
                "inputs": [{"path": str(path), "kind": "external"}
                           for path in [*paths, missing]]}}}))
            result = subprocess.run([sys.executable, "-B", str(SCRIPT), "run",
                                     "--profile", str(profile), "--node", "test",
                                     "--out", str(output), "--", "/bin/sh", "-c", "true"],
                                    env=env, capture_output=True, text=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("declared input missing", result.stderr)


if __name__ == "__main__":
    unittest.main()
