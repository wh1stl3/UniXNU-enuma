import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_vm_fault", DEVICE / "profiles/enuma/vm-fault-object.py")
vm_fault = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(vm_fault)


class VmFaultObjectTests(unittest.TestCase):
    SOURCE = ("void\nvm_page_validate_cs_mapped_slow(\n)\n{\n"
              "\tvm_object_t             object;\n\tmemory_object_offset_t  mo_offset;\n"
              "\tmemory_object_t         pager;\n\tstruct vnode            *vnode;\n"
              "\tint                     validated, tainted, nx;\n"
              "\t/* Boot-argument fixups of signed text land after validation, through the physical aperture, before any mapping. */\n}\n")

    def test_counters_surround_the_existing_fixup(self):
        result = vm_fault.stage(self.SOURCE)
        for name in ("sv", "taint", "novalid", "nx"):
            self.assertIn(f"ENUMA_FXD_INC(enuma_fxd_{name});", result)
        self.assertLess(result.index("ENUMA_FXD_INC(enuma_fxd_nx);"), result.index("/* Boot-argument"))

    def test_missing_or_duplicate_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                vm_fault.stage(text)


if __name__ == "__main__":
    unittest.main()
