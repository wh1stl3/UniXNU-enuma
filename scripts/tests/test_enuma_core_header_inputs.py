import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace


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
        (self.device / "profiles/enuma-core").mkdir(parents=True)
        (self.cache / "verified-git-blobs").mkdir(parents=True)
        self.entries = []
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
        self.assertEqual(module.prepare(self.device, self.cache), 29)
        self.assertEqual(module.prepare(self.device, self.cache), 29)
        link = self.device / "inputs/enuma-core-ext"
        self.assertTrue(link.is_symlink())
        self.assertEqual(link.resolve(), self.root / "external/enuma-core-ext")
        self.assertFalse((self.device / "out/enuma-core-ext").exists())
        for entry in self.entries:
            self.assertEqual(hashlib.sha256((self.device / entry["path"]).read_bytes()).hexdigest(),
                             entry["sha256"])

    def test_bad_source_is_rejected_before_copy(self):
        (self.cache / sorted(module.MANIFESTS)[0]).write_bytes(b"modified")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            module.prepare(self.device, self.cache)
        self.assertFalse((self.root / "external/enuma-core-ext").exists())

    def test_existing_copies_do_not_need_old_sources(self):
        self.assertEqual(module.prepare(self.device, self.cache), 29)
        for source in self.cache.rglob("*"):
            if source.is_file():
                source.unlink()
        self.assertEqual(module.prepare(self.device, self.cache), 29)

    def test_wrong_git_blob_is_rejected_even_if_sha256_matches(self):
        path = next((self.cache / "verified-git-blobs").iterdir())
        data = b"different header\n"
        path.write_bytes(data)
        next(e for e in self.entries if e["path"].endswith(path.name))["sha256"] = hashlib.sha256(data).hexdigest()
        self.write_profile()
        with self.assertRaisesRegex(ValueError, "Git blob mismatch"):
            module.prepare(self.device, self.cache)

    def test_existing_different_file_is_not_overwritten(self):
        target = self.root / "external/enuma-core-ext/.cache/sources" / sorted(module.MANIFESTS)[0]
        target.parent.mkdir(parents=True)
        target.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "refusing to overwrite"):
            module.prepare(self.device, self.cache)
        self.assertEqual(target.read_bytes(), b"keep")

    def test_foreign_input_link_is_rejected(self):
        old_store = self.device / "out/enuma-core-ext"
        old_store.mkdir(parents=True)
        (self.device / "inputs/enuma-core-ext").symlink_to(old_store, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "points elsewhere"):
            module.prepare(self.device, self.cache)

    def test_symlinked_external_parent_is_rejected(self):
        (self.root / "external").symlink_to(self.device / "out", target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "store must not be a symlink"):
            module.prepare(self.device, self.cache)

    def test_symlinked_store_directory_is_rejected(self):
        target = self.root / "external/enuma-core-ext"
        target.mkdir(parents=True)
        (target / ".cache").symlink_to(self.cache, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "store directory must not be a symlink"):
            module.prepare(self.device, self.cache)

    def test_archive_repeated_with_different_mtimes(self):
        node_path = SCRIPT.parent / "enuma_core_headers.py"
        node_spec = importlib.util.spec_from_file_location("core_headers_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        source, sdk, objroot = (self.root / name for name in ("source", "sdk", "objroot"))
        for path in (source, sdk, objroot, source / ".git"):
            path.mkdir()
        for path in (source / "z.h", source / "a.h", source / ".git/config",
                     sdk / "sdk.h", objroot / "object.h"):
            path.write_bytes(path.name.encode())
        first, second = self.root / "first.tar", self.root / "second.tar"
        node.write_headers_archive(first, source, sdk, objroot)
        for path in (source, sdk, objroot, source / "a.h", sdk / "sdk.h"):
            os.utime(path, (123456789, 123456789))
        node.write_headers_archive(second, source, sdk, objroot)
        self.assertEqual(hashlib.sha256(first.read_bytes()).digest(),
                         hashlib.sha256(second.read_bytes()).digest())
        with tarfile.open(first) as archive:
            members = archive.getmembers()
            self.assertEqual([m.name for m in members[:3]],
                             ["source", "source/a.h", "source/z.h"])
            self.assertFalse(any(".git" in Path(m.name).parts for m in members))
            self.assertTrue(all((m.mtime, m.uid, m.gid, m.uname, m.gname) ==
                                (0, 0, 0, "", "") for m in members))

    def test_archive_filters_and_relocates_ignorelist(self):
        node_path = SCRIPT.parent / "enuma_core_headers.py"
        node_spec = importlib.util.spec_from_file_location("core_headers_filter_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        archives = []
        for number in (1, 2):
            root = self.root / str(number)
            source, sdk, objroot = (root / name for name in ("source", "sdk", "objroot"))
            for path in (source / ".git", sdk, objroot / "san",
                         objroot / "SETUP/config", objroot / "cscope.genhdrs",
                         objroot / "DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT"):
                path.mkdir(parents=True)
            for path in (source / "a.h", source / "extra.hpp", source / "part.inc",
                         sdk / "sdk.h", objroot / "DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/meta_features.h"):
                path.write_text(path.name)
            (sdk / "sdk-link.h").symlink_to("sdk.h")
            for path in (source / ".git/config", source / "Makefile", source / "unit.c",
                         sdk / "unit.o", objroot / "SETUP/config/parser.h",
                         objroot / "cscope.genhdrs/file.h", objroot / "san/dependencies.d"):
                path.write_text(str(root))
            (objroot / "san/kasan-blacklist-arm64").write_text(
                f"src:{source}/osfmk/a.c\nsrc:{source}/san/b.c\n")
            node.normalize_ignorelist(objroot, source)
            archive = root / "headers.tar"
            node.write_headers_archive(archive, source, sdk, objroot)
            archives.append(archive)
        self.assertEqual(archives[0].read_bytes(), archives[1].read_bytes())
        with tarfile.open(archives[0]) as archive:
            files = {member.name for member in archive if member.isfile()}
            link = archive.getmember("fakeroot/sdk-link.h")
            self.assertTrue(link.issym())
            self.assertEqual(link.linkname, "sdk.h")
        self.assertEqual(files, {
            "source/a.h", "source/extra.hpp", "source/part.inc", "fakeroot/sdk.h",
            "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/meta_features.h",
            "build/ios-obj/san/kasan-blacklist-arm64",
        })
        common_path = SCRIPT.parent / "enuma_core_common.py"
        common_spec = importlib.util.spec_from_file_location("core_common_test", common_path)
        common = importlib.util.module_from_spec(common_spec)
        common_spec.loader.exec_module(common)
        extracted = self.root / "extracted"
        common.unpack_headers(archives[0], extracted)
        self.assertEqual((extracted / "fakeroot/sdk-link.h").read_text(), "sdk.h")
        self.assertEqual((extracted / "build/ios-obj/san/kasan-blacklist-arm64").read_text(),
                         f"src:{extracted}/source/osfmk/a.c\nsrc:{extracted}/source/san/b.c\n")

    def test_mig_uses_configured_xnu_build_rule_and_archives_kernel_headers(self):
        node_path = SCRIPT.parent / "enuma_core_headers.py"
        node_spec = importlib.util.spec_from_file_location("core_mig_headers_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        source, sdk, objroot = (self.root / name for name in ("source", "sdk", "objroot"))
        dest = objroot / "DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
        for path in (source, sdk, dest):
            path.mkdir(parents=True)
        regen = SimpleNamespace(XNU=source, SDK=sdk)
        with patch.object(node, "run") as run:
            node.generate_mig_headers(regen, objroot)
        args, kwargs = run.call_args
        self.assertEqual(args[0], ["make", "-f", dest / "Makefile", "build_all_recurse_into_mach",
                                   "build_all_recurse_into_device"])
        self.assertEqual(kwargs["cwd"], dest)
        self.assertEqual(kwargs["env"]["SRCROOT"], str(source))
        self.assertEqual(kwargs["env"]["SOURCE"], f"{source}/osfmk/")
        self.assertEqual(kwargs["env"]["MIGCOM"], "/opt/unixnu-linux/CommandLineTools/usr/libexec/migcom")
        self.assertEqual(kwargs["env"]["CURRENT_ARCH_CONFIG"], "ARM64")
        (dest / "mach").mkdir()
        (dest / "device").mkdir()
        (dest / "mach/resource_notify.h").write_text("generated\n")
        (dest / "mach/resource_notify_user.c").write_text("not archived\n")
        (dest / "device/device_server.h").write_text("generated\n")
        archive = self.root / "mig.tar"
        node.write_headers_archive(archive, source, sdk, objroot)
        with tarfile.open(archive) as tar:
            names = tar.getnames()
        self.assertIn("build/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/mach/resource_notify.h", names)
        self.assertIn("build/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/device/device_server.h", names)
        self.assertNotIn("build/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/mach/resource_notify_user.c", names)

    def test_ignorelist_rejects_missing_source_prefix(self):
        node_path = SCRIPT.parent / "enuma_core_headers.py"
        node_spec = importlib.util.spec_from_file_location("core_headers_bad_ignorelist_test", node_path)
        node = importlib.util.module_from_spec(node_spec)
        node_spec.loader.exec_module(node)
        objroot = self.root / "objroot"
        (objroot / "san").mkdir(parents=True)
        (objroot / "san/kasan-blacklist-arm64").write_text("src:/other/osfmk/a.c\n")
        with self.assertRaisesRegex(ValueError, "source prefix missing"):
            node.normalize_ignorelist(objroot, self.root / "source")


if __name__ == "__main__":
    unittest.main()
