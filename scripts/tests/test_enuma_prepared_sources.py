import importlib.util
from pathlib import Path
import tempfile
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_prepared_sources", DEVICE / "profiles/enuma/prepared-sources.py")
prepared = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prepared)


class PreparedSourcesTests(unittest.TestCase):
    def test_series_order_and_file_filter(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            tree = root / "tree"
            tree.mkdir()
            source = tree / prepared.SOURCES[0]
            source.parent.mkdir(parents=True)
            source.write_text("before\n")
            (root / "one.patch").write_text(
                "diff --git a/bsd/kern/bsd_init.c b/bsd/kern/bsd_init.c\n"
                "--- a/bsd/kern/bsd_init.c\n+++ b/bsd/kern/bsd_init.c\n"
                "@@ -1 +1 @@\n-before\n+middle\n"
                "diff --git a/not-selected b/not-selected\n"
                "--- a/not-selected\n+++ b/not-selected\n"
                "@@ -1 +1 @@\n-old\n+new\n")
            (root / "two.patch").write_text(
                "diff --git a/bsd/kern/bsd_init.c b/bsd/kern/bsd_init.c\n"
                "--- a/bsd/kern/bsd_init.c\n+++ b/bsd/kern/bsd_init.c\n"
                "@@ -1 +1 @@\n-middle\n+after\n")
            (root / "three.patch").write_text(
                "diff --git a/not-selected b/not-selected\n"
                "--- a/not-selected\n+++ b/not-selected\n"
                "@@ -1 +1 @@\n-old\n+new\n")
            series = root / "series"
            series.write_text("# comment\none.patch\n\ntwo.patch\nthree.patch\n")
            prepared.apply_series(tree, (series,))
            self.assertEqual(source.read_text(), "after\n")
            self.assertFalse((tree / "not-selected").exists())


if __name__ == "__main__":
    unittest.main()
