import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "prepare-enuma-core-ext-20261202.py"
spec = importlib.util.spec_from_file_location("core_external_inputs", SCRIPT)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class CoreHeaderInputsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.device = self.root / "device"
        self.cache = self.root / "cache"
        (self.device / "inputs").mkdir(parents=True)
        (self.device / "out/headers-20261202").mkdir(parents=True)
        (self.device / "profiles/enuma-core").mkdir(parents=True)
        (self.cache / "verified-git-blobs").mkdir(parents=True)
        self.entries = []
        self.add(module.REGEN, b"generator\n", self.device / "out/headers-20261202/regen.py")
        for name in sorted(module.MANIFESTS):
            self.add(module.SOURCES / name, name.encode(), self.cache / name)
        for index in range(26):
            data = f"header {index}\n".encode()
            name = hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()
            self.add(module.SOURCES / "verified-git-blobs" / name, data,
                     self.cache / "verified-git-blobs" / name)
        self.write_profile()

    def add(self, relative, data, original):
        original.write_bytes(data)
        self.entries.append({"path": str(module.PREFIX / relative),
                             "sha256": hashlib.sha256(data).hexdigest(), "kind": "external"})

    def write_profile(self):
        path = self.device / "profiles/enuma-core/profile.json"
        path.write_text(json.dumps({"nodes": {"headers": {"inputs": self.entries}}}))

    def test_copies_and_reuses_matching_files(self):
        self.assertEqual(module.prepare(self.device, self.cache), 30)
        self.assertEqual(module.prepare(self.device, self.cache), 30)
        link = self.device / "inputs/enuma-core-ext"
        self.assertTrue(link.is_symlink())
        self.assertEqual(link.resolve(), self.device / "out/enuma-core-ext")
        for entry in self.entries:
            self.assertEqual(hashlib.sha256((self.device / entry["path"]).read_bytes()).hexdigest(),
                             entry["sha256"])

    def test_bad_source_is_rejected_before_copy(self):
        (self.cache / sorted(module.MANIFESTS)[0]).write_bytes(b"modified")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            module.prepare(self.device, self.cache)
        self.assertFalse((self.device / "out/enuma-core-ext").exists())

    def test_existing_copies_do_not_need_old_sources(self):
        self.assertEqual(module.prepare(self.device, self.cache), 30)
        (self.device / "out/headers-20261202/regen.py").unlink()
        for source in self.cache.rglob("*"):
            if source.is_file():
                source.unlink()
        self.assertEqual(module.prepare(self.device, self.cache), 30)

    def test_wrong_git_blob_is_rejected_even_if_sha256_matches(self):
        path = next((self.cache / "verified-git-blobs").iterdir())
        data = b"different header\n"
        path.write_bytes(data)
        next(e for e in self.entries if e["path"].endswith(path.name))["sha256"] = hashlib.sha256(data).hexdigest()
        self.write_profile()
        with self.assertRaisesRegex(ValueError, "Git blob mismatch"):
            module.prepare(self.device, self.cache)

    def test_existing_different_file_is_not_overwritten(self):
        target = self.device / "out/enuma-core-ext/headers-20261202/regen.py"
        target.parent.mkdir(parents=True)
        target.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "refusing to overwrite"):
            module.prepare(self.device, self.cache)
        self.assertEqual(target.read_bytes(), b"keep")

    def test_foreign_input_link_is_rejected(self):
        (self.device / "inputs/enuma-core-ext").symlink_to(self.cache, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "points elsewhere"):
            module.prepare(self.device, self.cache)

    def test_symlinked_store_directory_is_rejected(self):
        target = self.device / "out/enuma-core-ext"
        target.mkdir()
        (target / ".cache").symlink_to(self.cache, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "store directory must not be a symlink"):
            module.prepare(self.device, self.cache)


if __name__ == "__main__":
    unittest.main()
