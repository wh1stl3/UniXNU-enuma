import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
BUILD_SPEC = importlib.util.spec_from_file_location("enuma_build", DEVICE / "profiles/enuma/build.py")
build = importlib.util.module_from_spec(BUILD_SPEC)
BUILD_SPEC.loader.exec_module(build)


class EnumaBuildCleanupTests(unittest.TestCase):
    def _run_main(self, work_root, returncode, extra_args=()):
        with tempfile.TemporaryDirectory() as adt_tmp:
            def fake_mkdtemp(prefix="", dir=None):
                path = Path(adt_tmp) / f"{prefix}test"
                path.mkdir()
                return str(path)

            def fake_run(command, check=False):
                (work_root / "build-new123").mkdir(parents=True, exist_ok=True)
                (work_root / "build-new123" / "artifact.tmp").write_text("temp", encoding="utf-8")
                return subprocess.CompletedProcess(command, returncode)

            argv = ["build.py", "--work-root", str(work_root), *extra_args]
            with mock.patch.object(sys, "argv", argv), \
                 mock.patch.object(build.tempfile, "mkdtemp", side_effect=fake_mkdtemp), \
                 mock.patch.object(build.subprocess, "run", side_effect=fake_run):
                return build.main()

    def test_success_cleans_only_new_build_dirs(self):
        with tempfile.TemporaryDirectory() as temporary:
            work_root = Path(temporary) / ".bk-work"
            other_build = work_root / "build-other"
            non_build = work_root / "misc-dir"
            other_build.mkdir(parents=True)
            non_build.mkdir(parents=True)

            rc = self._run_main(work_root, returncode=0)

            self.assertEqual(rc, 0)
            self.assertFalse((work_root / "build-new123").exists())
            self.assertTrue(other_build.is_dir())
            self.assertTrue(non_build.is_dir())

    def test_failure_preserves_new_build_dir(self):
        with tempfile.TemporaryDirectory() as temporary:
            work_root = Path(temporary) / ".bk-work"
            other_build = work_root / "build-other"
            other_build.mkdir(parents=True)

            rc = self._run_main(work_root, returncode=2)

            self.assertEqual(rc, 2)
            self.assertTrue((work_root / "build-new123").is_dir())
            self.assertTrue(other_build.is_dir())

    def test_keep_work_preserves_new_build_dir_on_success(self):
        with tempfile.TemporaryDirectory() as temporary:
            work_root = Path(temporary) / ".bk-work"
            other_build = work_root / "build-other"
            other_build.mkdir(parents=True)

            rc = self._run_main(work_root, returncode=0, extra_args=("--keep-work",))

            self.assertEqual(rc, 0)
            self.assertTrue((work_root / "build-new123").is_dir())
            self.assertTrue(other_build.is_dir())

    def test_why_rebuild_flag_is_forwarded_to_bk_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            work_root = Path(temporary) / ".bk-work"
            work_root.mkdir(parents=True)
            recorded = []

            with tempfile.TemporaryDirectory() as adt_tmp:
                def fake_mkdtemp(prefix="", dir=None):
                    path = Path(adt_tmp) / f"{prefix}test"
                    path.mkdir()
                    return str(path)

                def fake_run(command, check=False):
                    recorded.append(command)
                    return subprocess.CompletedProcess(command, 0)

                argv = ["build.py", "--work-root", str(work_root), "--why-rebuild"]
                with mock.patch.object(sys, "argv", argv), \
                     mock.patch.object(build.tempfile, "mkdtemp", side_effect=fake_mkdtemp), \
                     mock.patch.object(build.subprocess, "run", side_effect=fake_run):
                    rc = build.main()

            self.assertEqual(rc, 0)
            self.assertEqual(len(recorded), 1)
            self.assertIn("--why-rebuild", recorded[0])


if __name__ == "__main__":
    unittest.main()
