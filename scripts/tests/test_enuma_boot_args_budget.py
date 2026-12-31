import json
from pathlib import Path
import re
import unittest


DEVICE = Path(__file__).resolve().parents[2]
BOOT_ARGS_JSON = DEVICE / "profiles/enuma/boot_args.json"
BUILTIN_C = DEVICE / "package/power/EnumaBuiltinBootArgs.c"
BUDGET_BYTES = 300


def _parse_builtin_args(path: Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    # Concatenate adjacent C string literals inside PE_builtin_boot_args[] = ...;
    m = re.search(r"PE_builtin_boot_args\[\]\s*=\s*(.*?);", text, flags=re.DOTALL)
    if not m:
        raise AssertionError("PE_builtin_boot_args[] definition not found")
    joined = "".join(re.findall(r'"([^"]*)"', m.group(1)))
    return [tok for tok in joined.split() if tok]


class BootArgsBudgetTests(unittest.TestCase):
    def test_cmdline_within_300b_budget_and_keeps_required_keys(self):
        cfg = json.loads(BOOT_ARGS_JSON.read_text(encoding="utf-8"))
        kargs = cfg["kernel_args"]
        omit = set(cfg.get("perf_omit_kernel_args", []))
        perf_args = [a for a in kargs if a not in omit]

        cmdline = " ".join(kargs)
        perf_cmdline = " ".join(perf_args)
        self.assertLessEqual(len(cmdline.encode("ascii")), BUDGET_BYTES, f"full cmdline too long: {len(cmdline)} B")
        self.assertLessEqual(len(perf_cmdline.encode("ascii")), BUDGET_BYTES, f"perf cmdline too long: {len(perf_cmdline)} B")

        for req in (
            "native-ufs-root=1",
            "sheng-pmgr=2",
            "amfi_get_out_of_my_way=1",
            "sheng-lite=1",
            "-no_corpses",
            "-no_slto_panic",
            "enuma-gpu=1",
            "sheng-data-persist=2",
            "wallpaper-freeze=1",
            "ca-free-wakeup=1",
        ):
            self.assertIn(req, perf_args)

        self.assertFalse(any(a.startswith("enuma-baseband=1") for a in kargs))

    def test_builtin_boot_args_has_migrated_keys_and_no_duplicates(self):
        tokens = _parse_builtin_args(BUILTIN_C)
        keys = [t.split("=", 1)[0] for t in tokens]
        self.assertEqual(len(keys), len(set(keys)), f"duplicate keys in PE_builtin_boot_args: {keys}")
        self.assertFalse(any(t.startswith("enuma-baseband=1") for t in tokens))

        for migrated in (
            "pmgr=2",
            "offline-mobile-graphics-load=1",
            "offline-legacy-register=1",
            "offline-legacy-phase=4",
            "offline-legacy-gop=1",
            "offline-legacy-pm=1",
            "offline-legacy-validate=1",
            "offline-legacy-transfer=1",
            "offline-legacy-cpu-present=1",
            "enuma-cpufreq=2",
            "enuma-wifi=1",
            "enuma-bt=1",
            "enuma-camera=2",
            "enuma-usb-cdc=1",
            "sheng-vsync=120",
            "sheng-dpu-scanout=2",
        ):
            self.assertIn(migrated, tokens)


if __name__ == "__main__":
    unittest.main()
