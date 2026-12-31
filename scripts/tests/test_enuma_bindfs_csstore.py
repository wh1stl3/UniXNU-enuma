import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[2]


class BindfsCsstoreTests(unittest.TestCase):
    def test_bind_vfsops_verifies_lower_identity_and_uuid(self):
        src = (DEVICE / "profiles/enuma/bind-vfsops-object.py").read_text(encoding="utf-8")
        self.assertIn("BINDVPTOLOWERVP(*vpp) != lowervp", src)
        self.assertLess(
            src.index("BINDVPTOLOWERVP(*vpp) != lowervp"),
            src.index("\\tvnode_put(lowervp);\\n\"\n        \"\\tkfree_data(lowerpath"),
        )
        self.assertIn("enuma_bindfs_derive_uuid", src)
        self.assertIn("ATTR_VOL_UUID", src)
        self.assertIn("MNTK_PATH_FROM_ID", src)

    def test_vfs_syscalls_covers_cryptexes_and_applications(self):
        src = (DEVICE / "profiles/enuma/vfs-syscalls-object.py").read_text(encoding="utf-8")
        self.assertIn('"/private/preboot/Cryptexes/"', src)
        self.assertIn('"/Applications"', src)
        self.assertGreaterEqual(src.count('strcmp(comm, "coreservicesd") != 0'), 2)


if __name__ == "__main__":
    unittest.main()
