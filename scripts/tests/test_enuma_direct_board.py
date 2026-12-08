import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
direct = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(direct)


class DirectBoardTests(unittest.TestCase):
    def record(self, component, language):
        tree = "/private/xnu-tree"
        source = tree + "/.cache/xnu-work/unit.c"
        return {
            "directory": tree + "/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/"
                         + component + "/DEVELOPMENT",
            "file": source,
            "arguments": ["clang", language, source, "-o", "old.o",
                          "-fsanitize-ignorelist=" + tree + "/build/xnu/ios-obj/san/list",
                          "-ffile-prefix-map=" + tree + "=/__enuma_build__",
                          "-fmacro-prefix-map=" + tree + "/.cache/xnu-work=/__enuma_xnu_source__",
                          "-Wno-cast-align", "-I", tree + "/.cache/xnu-work/bsd",
                          "-I", tree + "/.cache/fakeroot/usr/local/include"],
        }

    def test_retargets_declared_xnu_paths_and_source(self):
        source, output = Path("/package/EnumaUfsOwnerQuery.cpp"), Path("/out/query.o")
        cwd, args = direct.retarget(self.record("iokit", "-xc++"), Path("/headers"),
                                    "iokit", source, output)
        self.assertEqual(cwd, Path("/headers/build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"))
        self.assertEqual(args[2:5], [str(source), "-o", str(output)])
        self.assertIn("-fsanitize-ignorelist=/headers/build/ios-obj/san/list", args)
        self.assertIn("/headers/source/bsd", args)
        self.assertIn("/headers/fakeroot/usr/local/include", args)
        self.assertIn("-ffile-prefix-map=/=/__enuma_build__", args)
        self.assertIn("-fdebug-compilation-dir=/__enuma_build__", args)
        self.assertFalse(any(a.startswith("-fmacro-prefix-map=") for a in args))
        self.assertFalse(any("/private/xnu-tree" in a for a in args))

    def test_watchdog_flags_preserve_candidate_configuration(self):
        record = self.record("bsd", "-xc")
        _, args = direct.watchdog_command(record, Path("/headers"), Path("/policy.c"),
                                          Path("/out/policy.o"), Path("/owner.h"))
        anchor = args.index("-Wno-cast-align")
        flags = [item for value in direct.OWNER_FLAGS for item in ("-D", value)]
        self.assertEqual(args[anchor - len(flags) - 2:anchor], flags + ["-include", "/owner.h"])
        self.assertEqual(args[-3:], ["-D", "XNU_ENUMA_PATH_PROBE=1", "-mgeneral-regs-only"])

    def test_retargets_logical_toolchain(self):
        record = self.record("bsd", "-xc")
        record["arguments"][0] = "/__enuma_toolchain__/llvm/bin/clang-24"
        _, args = direct.retarget(record, Path("/headers"), "bsd",
                                  Path("/source"), Path("/output"))
        self.assertEqual(args[0], "/opt/unixnu-linux/llvm/bin/clang-24")

    def test_rejects_unexpected_record_layout(self):
        record = self.record("bsd", "-xc")
        with self.assertRaisesRegex(ValueError, "compile directory"):
            direct.retarget(record, Path("/headers"), "iokit", Path("/source"), Path("/output"))
        record["arguments"].append(record["file"])
        with self.assertRaisesRegex(ValueError, "compile source or output"):
            direct.retarget(record, Path("/headers"), "bsd", Path("/source"), Path("/output"))

    def test_first_compiler_error_is_reported(self):
        self.assertEqual(direct.first_error("warning\nunit.c:4:2: error: first\n"
                                            "unit.c:8:2: error: later\n", 1),
                         "unit.c:4:2: error: first")
        self.assertEqual(direct.first_error("no diagnostic\n", 2), "command exited 2")

    def test_profile_declares_node_inputs_and_outputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["direct-board"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "xnu-objects"])
        self.assertEqual(node["outputs"], ["{out}/result/EnumaUfsOwnerQuery.o",
                                           "{out}/result/BootWatchdogPolicy.o",
                                           "{out}/result/libEnumaBootWatchdogPolicy.a",
                                           "{out}/result/direct-board.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
