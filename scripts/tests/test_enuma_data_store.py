#!/usr/bin/env python3
import pathlib
import runpy
import subprocess
import tempfile
import unittest

DEVICE = pathlib.Path(__file__).resolve().parents[2]
FROZEN = DEVICE / "candidates/shengufs-r64-source-20261129/Source"
BUILD = runpy.run_path(str(DEVICE / "candidates/enuma-data-store-20261201/build.py"))


class DataStoreCandidate(unittest.TestCase):
    def test_layout_and_initializer(self):
        source = BUILD["stage"]((FROZEN / "native/NativeUfs.cpp").read_text())
        start = source.index("      gPendingStoreGeometry = {")
        end = source.index("      };", start) + len("      };")
        initializer = source[start:end]
        test = (FROZEN / "headers/tests/RootLayout.cpp").read_text()
        for name in ("RootDiagnostics.h", "RootLayout.h"):
            test = test.replace(f'"../{name}"', f'"{FROZEN / "headers" / name}"')
        seam = "  bool result=findRootLayout(&layout,&why);\n"
        self.assertEqual(test.count(seam), 1)
        injected = """
  struct StoreGeometry {
    bool valid, ownerVerified, storeBound;
    uint64_t first, last, imageBytes, entriesLba;
    uint32_t headerCrc, entriesCrc, entryCount;
  } gPendingStoreGeometry = {};
  if (result && layout.manifestStatus == 0) {
    RootLayout *layoutPtr = &layout;
    RootLayout *layout = layoutPtr;
""" + initializer + """
  }
  assert(gPendingStoreGeometry.storeBound ==
         bool(XNU_ENUMA_DATA_STORE && result && status == 0));
"""
        test = test.replace(seam, seam + injected, 1)
        with tempfile.TemporaryDirectory(prefix="enuma-data-store-") as tmp:
            path = pathlib.Path(tmp) / "RootLayout.cpp"
            path.write_text(test)
            for enabled in (0, 1):
                binary = pathlib.Path(tmp) / f"layout-{enabled}"
                subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra",
                                "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                                f"-DXNU_ENUMA_DATA_STORE={enabled}", str(path), "-lcrypto",
                                "-o", str(binary)], check=True)
                subprocess.run([str(binary)], check=True)

    def test_window_formula(self):
        source = (FROZEN / "native/NativeUfs.cpp").read_text()
        self.assertIn("uint64_t first = gStoreGeometry.last + 1 - reserve - blocks;", source)
        first, last = 2686976, 61880314
        reserve, blocks = 1024 * 256, 524186
        start = last + 1 - reserve - blocks
        self.assertEqual((start, start + blocks), (61093985, 61618171))
        root_end = first + 9382658048 // 4096
        self.assertLessEqual(first, start)
        self.assertLessEqual(root_end + 1024, start)
        self.assertLessEqual(start + blocks, last + 1)
        self.assertLessEqual(start + blocks, 61880315)


if __name__ == "__main__":
    unittest.main()
