import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, DEVICE / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


arm = load("enuma_arm_drivers", "profiles/enuma/arm-drivers.py")
direct = load("enuma_direct_board", "profiles/enuma/direct-board.py")


class ArmDriverTests(unittest.TestCase):
    def test_environment_uses_official_clang_warning_overrides(self):
        env = arm.environment(Path("/tree"), {"CPATH": "/wrong",
                                               "CCC_OVERRIDE_OPTIONS": "untrusted"})
        self.assertNotIn("CPATH", env)
        self.assertEqual(env["CCC_OVERRIDE_OPTIONS"],
                         "# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global")
        self.assertEqual(env["UNIXNU_SDKROOT"], "/tree/.cache/fakeroot")
        self.assertEqual(env["DARWIN_TRIPLE"], "arm64-apple-ios17.0")
        self.assertEqual(env["CROSS_EXTRA_FLAGS"], "-mllvm -disable-atexit-based-global-dtor-lowering")

    def test_staged_compile_record_is_self_contained(self):
        root = "/old/tree"
        source = root + "/.cache/xnu-work/iokit/Kernel/IOPlatformExpert.cpp"
        record = {"directory": root + "/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT",
                  "file": source,
                  "arguments": ["clang", "-xc++", source, "-o", "IOPlatformExpert.cpo",
                                "-I", root + "/.cache/xnu-work/iokit"]}
        result = arm.staged_record(direct, record, Path("/headers"))
        self.assertEqual(result["arguments"].count(result["file"]), 1)
        self.assertEqual(result["directory"],
                         "/headers/build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT")
        self.assertIn("/headers/source/iokit", result["arguments"])
        self.assertFalse(any(root in arg for arg in result["arguments"]))

    def test_profile_contains_expected_components_and_dependencies(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["arm-drivers"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "xnu-objects"])
        paths = {item["path"] for item in node["inputs"] if "path" in item}
        self.assertIn(str(arm.BASE / "scripts/build-arm-driver.py"), paths)
        self.assertIn(str(arm.BASE / "components.toml"), paths)
        for name, _, revision, unit in arm.COMPONENTS:
            self.assertIn(str(arm.BASE / "drivers" / name / (unit + ".cpp")), paths)
            self.assertEqual(len(revision), 40)
        self.assertIn(str(arm.BASE / "scripts/data/native-aes-original-bindings.S"), paths)
        self.assertIn(str(arm.BASE / "drivers/SoftwareAES/OriginalAESABI.h"), paths)
        self.assertEqual(node["outputs"], [
            "{out}/result/ArmDTPlatform.o", "{out}/result/libArmDTPlatform.a",
            "{out}/result/ArmCpu.o", "{out}/result/libArmCpu.a",
            "{out}/result/NativeAES.o", "{out}/result/software-aes-bindings.o",
            "{out}/result/libSoftwareAES.a",
            "{out}/result/arm-drivers.json"])
        self.assertEqual(next(reversed(profile["nodes"])), "definition")


if __name__ == "__main__":
    unittest.main()
