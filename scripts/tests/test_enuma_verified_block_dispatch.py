import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT.parent.parent / "UniXNU"


class DispatchTests(unittest.TestCase):
    def test_official_link_names_are_byte_identical(self):
        spec = importlib.util.spec_from_file_location(
            "dispatch_builder", ROOT / "scripts/build-enuma-verified-block-dispatch.py")
        builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(builder)
        with tempfile.TemporaryDirectory() as temp:
            tree = Path(temp)
            for directory, native, alias in (
                ("virtio-mmio-block", "NativeVirtioBlock.o", "VirtioMmioBlock.o"),
                ("ram-block", "NativeRamBlock.o", "RamBlock.o"),
            ):
                output = tree / "build" / directory
                output.mkdir(parents=True)
                (output / native).write_bytes(native.encode())
            builder.copy_storage_aliases(tree)
            for directory, native, alias in (
                ("virtio-mmio-block", "NativeVirtioBlock.o", "VirtioMmioBlock.o"),
                ("ram-block", "NativeRamBlock.o", "RamBlock.o"),
            ):
                output = tree / "build" / directory
                self.assertEqual((output / native).read_bytes(), (output / alias).read_bytes())

    def test_actual_dispatch_and_provider_filter(self):
        mocks = (ROOT / "scripts/tests/enuma_ufs_owner_query_host.cpp").read_text()
        mocks = mocks[:mocks.index("static bool IOGetBootManifestHash")]
        wrapper = (ROOT / "package/EnumaVirtioBlockWrapper.cpp").read_text()
        begin = wrapper.index('extern "C" int enuma_virtio_ufs_not_supported(')
        end = wrapper.index('\nextern "C" int enuma_virtio_block_is_provider(', begin)
        virtio_filter = wrapper[begin:end]
        dispatcher = (ROOT / "package/EnumaVerifiedBlockDispatch.cpp").read_text()
        dispatcher = "\n".join(line for line in dispatcher.splitlines() if not line.startswith("#include"))
        fixture = (ROOT / "scripts/tests/enuma_verified_block_dispatch_host.cpp").read_text()
        fixture = fixture.replace("// INSERT_VIRTIO_FILTER", virtio_filter)
        fixture = fixture.replace("// INSERT_DISPATCH_IMPLEMENTATION", dispatcher)
        env = dict(os.environ, PATH="/usr/bin:/bin", ASAN_OPTIONS="detect_leaks=0")
        env.pop("CCC_OVERRIDE_OPTIONS", None)
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "dispatch.cpp"
            executable = Path(temp) / "dispatch"
            source.write_text(mocks + "\n" + fixture)
            subprocess.run(["/usr/bin/c++", "-std=c++17", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", "-I", str(BASE / "kits/VerifiedRoot/include"),
                            str(source), "-o", str(executable)], env=env, check=True)
            subprocess.run([str(executable)], env=env, check=True)


if __name__ == "__main__":
    unittest.main()
