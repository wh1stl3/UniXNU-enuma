import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[2]


class BindfsCsstoreTests(unittest.TestCase):
    def test_bind_vfsops_verifies_lower_identity_uuid_and_timestamps(self):
        src = (DEVICE / "profiles/enuma/bind-vfsops-object.py").read_text(encoding="utf-8")
        self.assertIn("BINDVPTOLOWERVP(*vpp) != lowervp", src)
        self.assertLess(
            src.index("BINDVPTOLOWERVP(*vpp) != lowervp"),
            src.index("\\tvnode_put(lowervp);\\n\"\n        \"\\tkfree_data(lowerpath"),
        )
        self.assertIn("enuma_bindfs_derive_uuid", src)
        self.assertIn("ATTR_VOL_UUID", src)
        self.assertIn("MNTK_PATH_FROM_ID", src)
        # /Applications ATTR_VOL_UUID must graft to lower root OS volume UUID for non-coreservicesd
        self.assertIn("grafted_root = 1", src)
        self.assertIn('strcmp(comm, \\"coreservicesd\\") != 0', src)
        # Forward APFS timestamps instead of zeroing them
        self.assertIn("VFSATTR_WANTED(vfap, f_create_time);", src)
        self.assertIn("VFSATTR_IS_SUPPORTED(&vfa, f_create_time)", src)

    def test_vfs_syscalls_covers_cryptexes_and_applications_grafts_to_root(self):
        src = (DEVICE / "profiles/enuma/vfs-syscalls-object.py").read_text(encoding="utf-8")
        self.assertIn('"/private/preboot/Cryptexes/"', src)
        self.assertIn('"/Applications"', src)
        # Must look up "/" (root OS volume), NOT "/Applications" (which was a no-op returning bindfs fsid)
        self.assertIn('vnode_lookup("/", 0, &avp', src)
        self.assertNotIn('vnode_lookup("/Applications", 0, &avp', src)
        self.assertGreaterEqual(src.count('strcmp(comm, "coreservicesd") != 0'), 2)


if __name__ == "__main__":
    unittest.main()
