import importlib.util
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_vm_unix", DEVICE / "profiles/enuma/vm-unix-object.py")
vm_unix = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(vm_unix)


class VmUnixObjectTests(unittest.TestCase):
    SOURCE = ("__attribute__((noinline))\nstatic void\nenuma_sr_check(void)\n{\n"
              '\t\tprintf("enuma-sr: check ret=%d first=%u\\n", error, (unsigned int)first);\n'
              "}\n")

    def test_shared_region_observation_is_inserted_once(self):
        result = vm_unix.stage(self.SOURCE)
        self.assertEqual(result.count('#include "once-report.h"'), 1)
        self.assertEqual(result.count("enuma_once_sr_publish(error, (unsigned int)first);"), 1)

    def test_missing_or_duplicate_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchors differ"):
                vm_unix.stage(text)

    def test_build_maps_staged_source_macro_path(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source, report = root / "original.c", root / "once-report.h"
            source.write_text(self.SOURCE)
            report.write_text("report\n")
            core = SimpleNamespace(
                unpack_headers=lambda archive, directory: directory.mkdir(),
                run=Mock())
            kdebug = SimpleNamespace(command=Mock(return_value=(root, ["clang"])))
            with patch.object(vm_unix, "SOURCE", source), patch.object(vm_unix, "REPORT", report), \
                 patch.object(vm_unix, "PATCHES", ()), \
                 patch.object(vm_unix, "load", side_effect=(core, kdebug)):
                vm_unix.build(root / "headers.tar", root / "result")
            argv = core.run.call_args.args[0]
            self.assertIn(f"-fmacro-prefix-map={root / 'result/source'}=/__enuma_xnu_source__", argv)
            self.assertIn("-iquote", argv)


if __name__ == "__main__":
    unittest.main()
