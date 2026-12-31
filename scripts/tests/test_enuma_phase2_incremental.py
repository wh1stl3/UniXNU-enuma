import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
FLAGS_SPEC = importlib.util.spec_from_file_location(
    "enuma_xnu_compile_flags", DEVICE / "profiles/enuma/xnu-compile-flags.py"
)
flags_mod = importlib.util.module_from_spec(FLAGS_SPEC)
FLAGS_SPEC.loader.exec_module(flags_mod)


def _write_records_tar(path: Path, records: dict[str, dict]):
    with tarfile.open(path, "w") as tar:
        for rel, obj in records.items():
            data = (json.dumps(obj) + "\n").encode("utf-8")
            info = tarfile.TarInfo(name=f"compile-records/{rel}.json")
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))


class Phase2IncrementalTests(unittest.TestCase):
    def test_profile_payload_base_isolation(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text(encoding="utf-8"))
        nodes = profile["nodes"]
        base_inputs = nodes["payload-base"]["inputs"]
        self.assertFalse(any(i.get("node") == "final-prelink" for i in base_inputs))
        self.assertFalse(any(i.get("path") == "profiles/enuma/boot_args.json" for i in base_inputs))
        self.assertFalse(any("adt-random" in (i.get("path") or "") for i in base_inputs))
        addon_entries = [
            i for i in base_inputs
            if i.get("path") == ".cache/firmware/adreno/gpuaddon-nativemetal.bin"
        ]
        self.assertEqual(len(addon_entries), 1, "payload-base must declare gpuaddon-nativemetal.bin")
        self.assertEqual(addon_entries[0].get("kind"), "external")
        self.assertTrue(addon_entries[0].get("sha256"))

        payload_inputs = nodes["payload"]["inputs"]
        self.assertTrue(any(i.get("node") == "payload-base" for i in payload_inputs))
        self.assertTrue(any(i.get("path") == "profiles/enuma/boot_args.json" for i in payload_inputs))

        bootimg_inputs = nodes["bootimg"]["inputs"]
        self.assertTrue(any(i.get("node") == "payload-base" for i in bootimg_inputs))
        self.assertTrue(any(i.get("node") == "final-prelink" for i in bootimg_inputs))
        self.assertTrue(any(i.get("path") == "profiles/enuma/boot_args.json" for i in bootimg_inputs))
        self.assertFalse(any(i.get("node") == "payload" for i in bootimg_inputs))

    def test_profile_six_nodes_decoupled_and_final_link_guarded(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text(encoding="utf-8"))
        nodes = profile["nodes"]
        for name in ("arm-drivers", "mockfs", "verified-root", "direct-board", "gpu-binding", "board-drivers"):
            refs = [i.get("node") for i in nodes[name]["inputs"] if "node" in i]
            self.assertIn("xnu-compile-flags", refs, f"{name} must depend on xnu-compile-flags")
            self.assertNotIn("xnu-objects", refs, f"{name} must not depend on xnu-objects")
        for keep in ("corecrypto", "pthread-kernel", "pmgr-binding", "display-binding", "hid-binding"):
            refs = [i.get("node") for i in nodes[keep]["inputs"] if "node" in i]
            self.assertIn("xnu-objects", refs, f"{keep} must keep xnu-objects dependency")
        fn_refs = [i.get("node") for i in nodes["final-native"]["inputs"] if "node" in i]
        self.assertIn("xnu-compile-flags", fn_refs)
        self.assertIn("--compile-flags", nodes["final-native"]["command"])

    def test_verify_compile_flags_match_passes_and_catches_drift(self):
        base = {
            rel: {
                "directory": "/__enuma_build__/xnu",
                "file": f"/{rel}.c",
                "output": f"{rel}.o",
                "arguments": ["/opt/clang", "-arch", "arm64", "-DFOO=1", "-MJ", "a.json", "-c"],
            }
            for rel in flags_mod.TARGET_NAMES
        }
        with tempfile.TemporaryDirectory() as tmp:
            t_xnu = Path(tmp) / "xnu.tar"
            t_ok = Path(tmp) / "ok.tar"
            t_bad = Path(tmp) / "bad.tar"
            _write_records_tar(t_xnu, base)

            same_diff_mj = {
                k: {**v, "arguments": ["/opt/clang", "-arch", "arm64", "-DFOO=1", "-MJ", "b.json", "-c"]}
                for k, v in base.items()
            }
            _write_records_tar(t_ok, same_diff_mj)
            flags_mod.verify_compile_flags_match(t_xnu, t_ok)

            drifted = {k: dict(v) for k, v in base.items()}
            first = flags_mod.TARGET_NAMES[0]
            drifted[first]["arguments"] = ["/opt/clang", "-arch", "arm64", "-DFOO=2", "-MJ", "a.json", "-c"]
            _write_records_tar(t_bad, drifted)
            with self.assertRaisesRegex(ValueError, "compile-flags drift"):
                flags_mod.verify_compile_flags_match(t_xnu, t_bad)


if __name__ == "__main__":
    unittest.main()
