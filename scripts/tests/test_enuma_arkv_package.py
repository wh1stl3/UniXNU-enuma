import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_arkv_package", DEVICE / "profiles/enuma/package.py")
package = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(package)
BUILD_SPEC = importlib.util.spec_from_file_location("enuma_arkv_build", DEVICE / "profiles/enuma/build.py")
build = importlib.util.module_from_spec(BUILD_SPEC)
BUILD_SPEC.loader.exec_module(build)


class ArkvPackageTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("bash"), "requires bash")
    def test_build_launcher_preserves_exit_codes_and_logs(self):
        launcher = DEVICE / "profiles/enuma/run-build.sh"
        with tempfile.TemporaryDirectory() as temporary:
            for code in (0, 37):
                output = Path(temporary) / str(code)
                command = ("import sys; print('stdout'); "
                           f"print('stderr', file=sys.stderr); sys.exit({code})")
                result = subprocess.run(["bash", "-e", str(launcher), str(output),
                                         sys.executable, "-c", command], check=False)
                self.assertEqual(result.returncode, code)
                self.assertEqual((output / "exit-code").read_text().strip(), str(code))
                self.assertGreater(int((output / "launcher.pid").read_text()), 0)
                self.assertEqual(set((output / "build.log").read_text().splitlines()),
                                 {"stdout", "stderr"})

    def test_enabled_arkv_arguments_preserve_trace_and_fixups(self):
        args = package.KERNEL_ARGS
        for value in ("sheng-lite=1", "sheng-data-persist=2", "enuma-gpu=1"):
            self.assertEqual(args.count(value), 1)
        self.assertNotIn("sheng-lite=2", args)
        self.assertEqual(package.BB_COREACC_TEXT_FIXUP,
                         "backboardd,23bcc,03cd0114,c0035fd6")
        self.assertEqual(package.CB_SLIDER_TELEMETRY_TEXT_FIXUP,
                         "dyld_shared_cache_arm64.17,29e8088,e02700f9,ff2700f9")
        self.assertFalse(hasattr(package, "BB_PRESENTER_TEXT_FIXUP"))
        self.assertNotIn("trace=1", args)
        self.assertNotIn("enuma-gpu-wc=1", args)
        self.assertNotIn("armcpu-spi-ipi=1", args)
        self.assertNotIn("rd=md0-ramblock", args)
        self.assertFalse(any(value.startswith("sheng-data-reset") for value in args))

    def test_ramdisk_is_exactly_the_audited_payload(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "payload.img"
            image.write_bytes(b"payload bytes")
            report = root / "payload.json"
            report.write_text(json.dumps({"payload_sha256": hashlib.sha256(image.read_bytes()).hexdigest()}))
            output = root / "result"
            package.ramdisk_step(output, image, report)
            self.assertEqual((output / "ramdisk.img").read_bytes(), image.read_bytes())
            self.assertEqual(json.loads((output / "ramdisk.json").read_text())["sha256"],
                             hashlib.sha256(image.read_bytes()).hexdigest())
            report.write_text(json.dumps({"payload_sha256": "0" * 64}))
            with self.assertRaisesRegex(ValueError, "payload report"):
                package.ramdisk_step(root / "rejected", image, report)

    def test_payload_requires_completed_final_abi_checks(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            kernel = root / "kernel"
            kernel.write_bytes(b"kernel")
            report = root / "audit.json"
            slot = lambda count: {"linked_slots": {"checked": count, "passed": count, "first_failure": None}}
            audit = {"images": {"second_prelink": hashlib.sha256(b"kernel").hexdigest()},
                     "display": slot(358), "hid": slot(207), "pmgr": slot(340)}
            report.write_text(json.dumps(audit))
            package.validate_audit(kernel, report)
            audit["pmgr"]["linked_slots"]["passed"] = 339
            report.write_text(json.dumps(audit))
            with self.assertRaisesRegex(ValueError, "ABI audit"):
                package.validate_audit(kernel, report)

    def test_profile_uses_fresh_packaging_and_declared_seed(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        nodes = profile["nodes"]
        self.assertNotIn("abi-audit", nodes)
        self.assertNotIn("definition", nodes)
        self.assertIn({"node": "final-prelink", "kind": "generated"}, nodes["payload"]["inputs"])
        self.assertIn({"node": "payload", "kind": "generated"}, nodes["ramdisk"]["inputs"])
        self.assertIn({"node": "payload-base", "kind": "generated"}, nodes["bootimg"]["inputs"])
        self.assertIn({"node": "final-prelink", "kind": "generated"}, nodes["bootimg"]["inputs"])
        self.assertNotIn({"node": "payload", "kind": "generated"}, nodes["bootimg"]["inputs"])
        paths = [item["path"] for name in ("payload-base", "payload", "ramdisk", "bootimg")
                 for item in nodes[name]["inputs"] if "path" in item]
        self.assertIn("out/apple-inputs/data.ls-dirs-210g.dbr", paths)
        self.assertIn({"path": "profiles/enuma/adt-arkv.toml", "kind": "source"},
                      nodes["payload"]["inputs"])
        self.assertFalse(any(path.endswith(("boot.img", "payload.img")) for path in paths))
        seed = next(item for item in nodes["payload-base"]["inputs"]
                    if item.get("path") == "out/apple-inputs/data.ls-dirs-210g.dbr")
        self.assertEqual(seed["kind"], "external")
        self.assertEqual(seed["origin"], "external-input")
        self.assertEqual(set(seed["provenance"]), {"source", "generation", "irreproducible"})
        self.assertTrue(all(value.strip() for value in seed["provenance"].values()))
        self.assertEqual(seed["sha256"], "cd7d5ddb036ff1f1ac4364c1abb5d7a79b5b1c3b1eca6859000c8b2eb798010e")
        self.assertIn("2026-11-27", nodes["payload"]["_comment"])

    def test_payload_context_uses_the_seed_and_target_profile(self):
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ):
            root = Path(temporary)
            ctx = package.context(root, "payload", root / "kernel.macho")
            self.assertEqual(ctx.args.data_ramdisk, str(package.SEED))
            self.assertEqual(ctx.board["board"]["name"], "enuma")
            self.assertEqual(ctx.board["adt"]["chosen"]["u32"]["display-scale"], 2)
            self.assertNotIn("compatible", ctx.board["adt"]["root"]["string"])
            self.assertEqual(ctx.board["adt"]["product"]["string"]["artwork-display-gamut"], "sRGB")
            self.assertEqual(ctx.board["adt"]["root"]["string"]["model"], "iPad7,1")

    def test_bootimg_context_does_not_apply_payload_adt_overrides(self):
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ):
            root = Path(temporary)
            ctx = package.context(root, "bootimg", root / "ramdisk.img")
            self.assertEqual(ctx.board["adt"]["root"]["string"]["compatible"], "J120AP")
            self.assertNotIn("display-scale", ctx.board["adt"]["chosen"]["u32"])

    @unittest.skipUnless(shutil.which("dtc"), "requires dtc")
    def test_candidate_adt_uses_hardware_compatible_and_display_scale(self):
        sys.path.insert(0, str(package.BASE / "scripts"))
        from unixnu import devicetree
        parser_spec = importlib.util.spec_from_file_location(
            "enuma_adt_reader", DEVICE / "scripts/build-enuma-r22-memory-window.py")
        adt_reader = importlib.util.module_from_spec(parser_spec)
        parser_spec.loader.exec_module(adt_reader)
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ):
            ctx = package.context(Path(temporary), "payload", Path(temporary) / "kernel")
            dtb = devicetree.compile_hardware(ctx)
            hardware = devicetree.read_fdt(dtb.read_bytes())
            adt = devicetree.generate(dtb, ctx.board, unique_chip_id="1", data=True, trust=True)
            properties = adt_reader.read_properties(adt)
            self.assertEqual(properties[("device-tree", "compatible")],
                             hardware.properties["compatible"])
            self.assertEqual(properties[("device-tree", "product", "artwork-display-gamut")], b"sRGB\0")
            self.assertEqual(properties[("device-tree", "chosen", "display-scale")],
                             (2).to_bytes(4, "little"))
            self.assertEqual(properties[("device-tree", "model")], b"iPad7,1\0")

    def test_seed_is_pinned_and_changes_only_payload_and_downstream_keys(self):
        from bk.pipeline import build as build_nodes

        copy = ("import pathlib,sys;"
                "pathlib.Path(sys.argv[1]).write_bytes(pathlib.Path(sys.argv[2]).read_bytes())")
        payload = ("import argparse,hashlib,pathlib;"
                   "p=argparse.ArgumentParser();p.add_argument('out');p.add_argument('base');"
                   "p.add_argument('--adt-random-file');p.add_argument('--adt-random-sha256');"
                   "p.add_argument('--metal-backend', default='native');"
                   "a=p.parse_args();seed=pathlib.Path(a.adt_random_file).read_bytes();"
                   "assert hashlib.sha256(seed).hexdigest()==a.adt_random_sha256;"
                   "pathlib.Path(a.out).write_bytes(pathlib.Path(a.base).read_bytes()+seed)")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            profile = root / "profile.json"
            profile.write_text(json.dumps({"root": ".", "nodes": {
                "base": {"command": [sys.executable, "-c",
                                     "import pathlib,sys;pathlib.Path(sys.argv[1]).write_bytes(b'base')",
                                     "{out}/image"], "inputs": [], "outputs": ["{out}/image"]},
                "payload": {"command": [sys.executable, "-c", payload, "{out}/image", "{node:base}"],
                            "inputs": [{"node": "base", "kind": "generated"}],
                            "outputs": ["{out}/image"]},
                "ramdisk": {"command": [sys.executable, "-c", copy, "{out}/image", "{node:payload}"],
                            "inputs": [{"node": "payload", "kind": "generated"}],
                            "outputs": ["{out}/image"]},
                "bootimg": {"command": [sys.executable, "-c", copy, "{out}/image", "{node:ramdisk}"],
                            "inputs": [{"node": "ramdisk", "kind": "generated"}],
                            "outputs": ["{out}/image"]}}}))
            first_dir, second_dir = root / "first-seed", root / "second-seed"
            first_dir.mkdir()
            second_dir.mkdir()
            first_profile = build.prepare_profile(profile, first_dir, b"a" * 256)
            second_profile = build.prepare_profile(profile, second_dir, b"b" * 256)
            generated = json.loads(first_profile.read_text())
            self.assertEqual(generated["source_profile_sha256"], hashlib.sha256(profile.read_bytes()).hexdigest())
            seed_input = generated["nodes"]["payload"]["inputs"][-1]
            self.assertEqual(seed_input["sha256"], hashlib.sha256(b"a" * 256).hexdigest())
            self.assertIn(str(first_dir / "adt-random.bin"), generated["nodes"]["payload"]["command"])

            def run(name, selected):
                return build_nodes(selected, "", root / "work" / name, root / "cache", to="bootimg")

            first, executed, first_keys = run("one", first_profile)
            self.assertEqual(executed, ["base", "payload", "ramdisk", "bootimg"])
            self.assertEqual(first["bootimg"][0].read_bytes(), b"base" + b"a" * 256)
            warm, executed, warm_keys = run("two", first_profile)
            self.assertEqual(executed, [])
            self.assertEqual(first_keys, warm_keys)
            self.assertEqual(first["bootimg"][0].read_bytes(), warm["bootimg"][0].read_bytes())
            changed, executed, changed_keys = run("three", second_profile)
            self.assertEqual(executed, ["payload", "ramdisk", "bootimg"])
            self.assertEqual(first_keys["base"], changed_keys["base"])
            for name in ("payload", "ramdisk", "bootimg"):
                self.assertNotEqual(first_keys[name], changed_keys[name])
            self.assertEqual(changed["bootimg"][0].read_bytes(), b"base" + b"b" * 256)
            (second_dir / "adt-random.bin").write_bytes(b"c" * 256)
            with self.assertRaisesRegex(ValueError, "input mismatch"):
                run("four", second_profile)

    def test_seed_readback_rejects_length_and_digest_mismatches(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            seed = root / "seed"
            seed.write_bytes(b"a" * 255)
            with self.assertRaisesRegex(ValueError, "ADT random seed"):
                package.payload_step(root / "out", root / "kernel", root / "audit",
                                     seed, hashlib.sha256(seed.read_bytes()).hexdigest())
            seed.write_bytes(b"a" * 256)
            with self.assertRaisesRegex(ValueError, "ADT random seed"):
                package.payload_step(root / "out", root / "kernel", root / "audit", seed, "0" * 64)

    def test_direct_payload_without_keyed_entropy_is_rejected(self):
        result = subprocess.run([sys.executable, "-B", str(DEVICE / "profiles/enuma/package.py"),
                                 "payload", "--output", "unused", "--prelink", "a", "b",
                                 "--audit", "unused"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("declared ADT random seed", result.stderr)

    def test_direct_bootimg_without_keyed_entropy_is_rejected(self):
        result = subprocess.run([sys.executable, "-B", str(DEVICE / "profiles/enuma/package.py"),
                                 "bootimg", "--output", "unused", "--base", "x", "y",
                                 "--prelink", "a", "b"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("declared ADT random seed", result.stderr)

    def test_prepare_profile_injects_seed_into_direct_bootimg(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            seed = b"s" * 256
            generated = build.prepare_profile(DEVICE / "profiles/enuma/profile.json", root, seed, diag_level=0)
            cfg = json.loads(generated.read_text())
            bootimg = cfg["nodes"]["bootimg"]
            self.assertIn("--adt-random-file", bootimg["command"])
            self.assertIn("--adt-random-sha256", bootimg["command"])
            self.assertIn("--metal-backend", bootimg["command"])
            expected_sha = hashlib.sha256(seed).hexdigest()
            self.assertTrue(any(inp.get("sha256") == expected_sha for inp in bootimg["inputs"]))

    def test_seeded_builder_requires_one_exact_random_request_and_restores_module(self):
        sys.path.insert(0, str(package.BASE / "scripts"))
        from unixnu import devicetree, payload
        original = devicetree.os
        seed = b"z" * 256
        with mock.patch.object(payload, "build", side_effect=lambda *_: devicetree.os.urandom(256)) as invoke:
            package.build_seeded_payload(None, None, seed)
            invoke.assert_called_once()
        self.assertIs(devicetree.os, original)
        with mock.patch.object(payload, "build", return_value=None):
            with self.assertRaisesRegex(ValueError, "did not consume"):
                package.build_seeded_payload(None, None, seed)
        self.assertIs(devicetree.os, original)
        with mock.patch.object(payload, "build", side_effect=lambda *_: devicetree.os.urandom(32)):
            with self.assertRaisesRegex(ValueError, "unexpected"):
                package.build_seeded_payload(None, None, seed)
        self.assertIs(devicetree.os, original)

    @unittest.skipUnless(shutil.which("dtc"), "requires dtc")
    def test_actual_adt_generator_uses_declared_seed(self):
        sys.path.insert(0, str(package.BASE / "scripts"))
        from unixnu import devicetree, payload
        source = """/dts-v1/;
/ {
    compatible = "test,board"; model = "test";
    #address-cells = <2>; #size-cells = <2>;
    memory@80000000 { device_type = "memory"; reg = <0 0x80000000 0 0x20000000>; };
    cpus { #address-cells = <1>; #size-cells = <0>; timebase-frequency = <19200000>;
        cpu@0 { device_type = "cpu"; compatible = "arm,arm-v8"; reg = <0>; };
    };
};
"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            dts, dtb = root / "test.dts", root / "test.dtb"
            dts.write_text(source)
            subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(dtb), str(dts)],
                           check=True, capture_output=True)
            adts = []
            with mock.patch.object(payload, "build",
                                   side_effect=lambda *_: adts.append(devicetree.generate(dtb, {}))):
                package.build_seeded_payload(None, None, b"a" * 256)
                package.build_seeded_payload(None, None, b"b" * 256)
            header = b"random-seed".ljust(32, b"\0") + (256).to_bytes(4, "little")
            self.assertEqual(adts[0].count(header), 1)
            offset = adts[0].index(header) + len(header)
            self.assertEqual(adts[0][offset:offset + 256], b"a" * 256)
            self.assertEqual(adts[1][offset:offset + 256], b"b" * 256)
            self.assertEqual(adts[0][:offset] + adts[0][offset + 256:],
                             adts[1][:offset] + adts[1][offset + 256:])


if __name__ == "__main__":
    unittest.main()
