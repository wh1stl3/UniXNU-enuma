import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_kern_descrip", DEVICE / "profiles/enuma/kern-descrip-object.py")
kern_descrip = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(kern_descrip)


class KernDescripObjectTests(unittest.TestCase):
    def test_stage_injects_non_cprotect_compat_shim(self):
        sample = (
            "#include <sys/cprotect.h>\n"
            "\tcase F_GETPROTECTIONCLASS: {\n"
            "\t\tif (!error) {\n"
            "\t\t\tif (VATTR_IS_SUPPORTED(&va, va_dataprotect_class)) {\n"
            "\t\t\t\t*retval = va.va_dataprotect_class;\n"
            "\t\t\t} else {\n"
            "\t\t\t\terror = ENOTSUP;\n"
            "\t\t\t}\n"
            "\t\t}\n\n"
            "\t\tvnode_put(vp);\n"
            "\t}\n"
            "\tcase F_SETPROTECTIONCLASS: {\n"
            "\t\tVATTR_INIT(&va);\n"
            "\t\tVATTR_SET(&va, va_dataprotect_class, tmp);\n\n"
            "\t\terror = VNOP_SETATTR(vp, &va, ctx);\n\n"
            "\t\tvnode_put(vp);\n"
            "\t}\n"
        )
        patched = kern_descrip.stage(sample)
        self.assertIn("#include <sys/content_protection.h>\n", patched)
        self.assertIn("!(vfs_flags(vnode_mount(vp)) & MNT_CPROTECT)", patched)
        self.assertIn("*retval = PROTECTION_CLASS_D;", patched)
        self.assertIn("cp_is_valid_class(vnode_isdir(vp), (int32_t)tmp)", patched)


if __name__ == "__main__":
    unittest.main()
