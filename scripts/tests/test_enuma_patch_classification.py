import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_regen", DEVICE / "profiles/enuma/regen.py")
regen = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(regen)


class PatchClassificationTests(unittest.TestCase):
    def test_parse_patch_touched_files_handles_new_and_modified_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            patch = Path(tmp) / "sample.patch"
            patch.write_text(
                "diff --git a/osfmk/kern/foo.h b/osfmk/kern/foo.h\n"
                "--- /dev/null\n"
                "+++ b/osfmk/kern/foo.h\n"
                "@@ -0,0 +1 @@\n"
                "+#pragma once\n"
                "diff --git a/bsd/kern/bar.c b/bsd/kern/bar.c\n"
                "--- a/bsd/kern/bar.c\n"
                "+++ b/bsd/kern/bar.c\n"
                "@@ -1 +1 @@\n"
                "-int x;\n"
                "+int y;\n",
                encoding="utf-8",
            )
            self.assertEqual(
                regen.parse_patch_touched_files(patch),
                ["bsd/kern/bar.c", "osfmk/kern/foo.h"],
            )

    def test_header_or_meta_path_classification(self):
        for yes in (
            "osfmk/mach/arm/vm_param.h",
            "osfmk/kern/Makefile",
            "bsd/kern/syscalls.master",
            "makedefs/MakeInc.def",
            "config/MASTER.arm64.bcm2837",
            "osfmk/mach/foo.defs",
            "libkern/os/atomic_private.h",
        ):
            self.assertTrue(regen.is_header_or_meta_path(yes), f"expected meta: {yes}")
        for no in (
            "security/mac_vfs.c",
            "bsd/kern/kern_exec.c",
            "osfmk/arm/pmap/pmap.c",
            "osfmk/arm64/caches_asm.s",
        ):
            self.assertFalse(regen.is_header_or_meta_path(no), f"expected non-meta: {no}")

    def test_classify_synthetic_patches_routes_header_and_prepared_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pdir = root / "patches/xnu"
            pdir.mkdir(parents=True)
            (pdir / "os-series").write_text("component:XnuPrelink/patches/ext.patch\n", encoding="utf-8")
            (pdir / "series").write_text(
                "only-c.patch\ntouch-h.patch\ntouch-makefile.patch\ntouch-bsd-init.patch\n",
                encoding="utf-8",
            )
            (pdir / "only-c.patch").write_text(
                "--- a/security/mac_vfs.c\n+++ b/security/mac_vfs.c\n", encoding="utf-8"
            )
            (pdir / "touch-h.patch").write_text(
                "--- a/bsd/sys/foo.h\n+++ b/bsd/sys/foo.h\n", encoding="utf-8"
            )
            (pdir / "touch-makefile.patch").write_text(
                "--- a/osfmk/kern/Makefile\n+++ b/osfmk/kern/Makefile\n", encoding="utf-8"
            )
            (pdir / "touch-bsd-init.patch").write_text(
                "--- a/bsd/kern/bsd_init.c\n+++ b/bsd/kern/bsd_init.c\n", encoding="utf-8"
            )
            result = regen.classify_device_xnu_patches(root)
            self.assertEqual(
                result["headers"],
                ["patches/xnu/touch-h.patch", "patches/xnu/touch-makefile.patch"],
            )
            self.assertEqual(
                result["prepared_sources"],
                ["patches/xnu/touch-bsd-init.patch"],
            )
            self.assertNotIn("patches/xnu/only-c.patch", result["headers"])
            self.assertNotIn("patches/xnu/only-c.patch", result["prepared_sources"])

    def test_profile_json_matches_classified_patch_inputs(self):
        classified = regen.classify_device_xnu_patches(DEVICE)
        self.assertNotIn("patches/xnu/enuma-sandbox-metal-cache.patch", classified["headers"])
        self.assertNotIn("patches/xnu/enuma-sandbox-metal-cache.patch", classified["prepared_sources"])
        self.assertNotIn("patches/xnu/enuma-dyld-stable-boothash.patch", classified["headers"])
        self.assertNotIn("patches/xnu/enuma-dyld-stable-boothash.patch", classified["prepared_sources"])

        vm_ap = (DEVICE / "profiles/enuma/vm-apple-protect-object.py").read_text(encoding="utf-8")
        self.assertIn("uint32_t arg = 131072u;", vm_ap)
        self.assertIn("uint32_t arg = 32768u;", vm_ap)
        arkv = (DEVICE / "profiles/enuma/arkv-objects.py").read_text(encoding="utf-8")
        self.assertIn("enuma-dyld-boothash", arkv)
        self.assertIn("enuma-dyld-boothash-v1", arkv)
        self.assertNotIn("patches/xnu/arm64-ccidx-cache-info.patch", classified["headers"])
        self.assertNotIn("patches/xnu/native-ktrace-bg-policy.patch", classified["headers"])
        self.assertNotIn("patches/xnu/enuma-corpse-min-mb.patch", classified["headers"])
        self.assertNotIn("patches/xnu/enuma-builtin-boot-args.patch", classified["headers"])
        self.assertIn("patches/xnu/arm64-el1-ssbs-default.patch", classified["headers"])
        kms = (DEVICE / "profiles/enuma/kern-memorystatus-object.py").read_text(encoding="utf-8")
        self.assertIn("_s < 30", kms)
        vmf = (DEVICE / "profiles/enuma/vm-fault-object.py").read_text(encoding="utf-8")
        self.assertIn("CS_BITMAP_CLEAR", vmf)
        omo = (DEVICE / "profiles/enuma/outside-mem-objects.py").read_text(encoding="utf-8")
        self.assertIn("12000ULL", omo)

        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text(encoding="utf-8"))
        nodes = profile["nodes"]
        for node_name, expected in (
            ("headers", classified["headers"]),
            ("sdk-headers", classified["headers"]),
            ("xnu-compile-flags", classified["headers"]),
            ("prepared-sources", classified["prepared_sources"]),
        ):
            paths = [item["path"] for item in nodes[node_name]["inputs"] if "path" in item]
            self.assertNotIn("patches/xnu", paths, f"{node_name} must not depend on whole patches/xnu dir")
            actual_patches = sorted(p for p in paths if p.startswith("patches/xnu/") and p.endswith(".patch"))
            self.assertEqual(actual_patches, sorted(expected), f"{node_name} patch input mismatch")


if __name__ == "__main__":
    unittest.main()
