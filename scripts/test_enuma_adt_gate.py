#!/usr/bin/env python3
"""Unit tests for the enuma post-build ADT & kernel coupling gate and panic-fastboot hooks."""

from __future__ import annotations

import copy
import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest


DEVICE = Path(__file__).resolve().parents[1]
SOC = DEVICE.parent / "UniXNU-sm8250-common"
BASE = DEVICE.parent.parent / "UniXNU"
GATE_SCRIPT = DEVICE / "scripts/validate_enuma_adt_gate.py"
DTS = DEVICE / "dts/enuma.dts"
BOARD_TOML = DEVICE / "configs/enuma_ufs_boot.toml"
ADT_PROFILE = DEVICE / "profiles/enuma/adt-arkv.toml"

sys.path.insert(0, str(DEVICE / "scripts"))
import validate_enuma_adt_gate as gate  # noqa: E402


def _generate_real_adt() -> bytes:
    """Compile dts/enuma.dts with dtc and generate a real ADT via UniXNU devicetree.py."""
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu import devicetree

    board = tomllib.loads(BOARD_TOML.read_text(encoding="utf-8") + "\n" + ADT_PROFILE.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory() as tmp:
        dtb = Path(tmp) / "enuma.dtb"
        subprocess.run(
            ["dtc", "-I", "dts", "-O", "dtb", "-i", str(SOC / "dts"), "-o", str(dtb), str(DTS)],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return devicetree.generate(
            dtb,
            board,
            unique_chip_id="0123456789abcdef",
            data=True,
            trust=True,
            addon=False,
            root_policies=False,
        )


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class EnumaAdtGateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.real_adt_bytes = _generate_real_adt()
        cls.real_adt_tree = gate.parse_adt(cls.real_adt_bytes)

    def test_real_generated_adt_passes_all_gates(self) -> None:
        gate.validate_adt_gate(
            adt_bytes=self.real_adt_bytes,
            dts_path=DTS,
            board_toml_path=BOARD_TOML,
        )
        # Round-trip serialization must be byte-identical
        self.assertEqual(gate.serialize_adt(self.real_adt_tree), self.real_adt_bytes)
        # CLI invocation also passes
        with tempfile.TemporaryDirectory() as tmp:
            adt_file = Path(tmp) / "kernel.macho.adt"
            adt_file.write_bytes(self.real_adt_bytes)
            res = subprocess.run(
                [sys.executable, str(GATE_SCRIPT), "--adt", str(adt_file)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)

    def test_missing_cluster_type_on_cpu7_fails(self) -> None:
        tree = copy.deepcopy(self.real_adt_tree)
        cpu7 = tree.lookup("/cpus/cpu7")
        self.assertIsNotNone(cpu7)
        cpu7.properties = [(k, v) for k, v in cpu7.properties if k != "cluster-type"]
        mutated = gate.serialize_adt(tree)
        with self.assertRaisesRegex(ValueError, r"cpu7.*missing 'cluster-type'"):
            gate.validate_adt_gate(adt_bytes=mutated, dts_path=DTS, board_toml_path=BOARD_TOML)

    def test_wrong_cluster_type_on_cpu4_fails(self) -> None:
        tree = copy.deepcopy(self.real_adt_tree)
        cpu4 = tree.lookup("/cpus/cpu4")
        self.assertIsNotNone(cpu4)
        cpu4.properties = [
            (k, struct.pack("<I", ord("E")) if k == "cluster-type" else v)
            for k, v in cpu4.properties
        ]
        mutated = gate.serialize_adt(tree)
        with self.assertRaisesRegex(ValueError, r"cpu4.*mismatch.*'E'.*'P'"):
            gate.validate_adt_gate(adt_bytes=mutated, dts_path=DTS, board_toml_path=BOARD_TOML)

    def test_oversized_owned_memory_size_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bad_toml = Path(tmp) / "enuma_ufs_boot.toml"
            text = BOARD_TOML.read_text(encoding="utf-8")
            replaced = text.replace('owned_memory_size = "0xaa000000"', 'owned_memory_size = "0x170000000"')
            self.assertNotEqual(text, replaced)
            bad_toml.write_text(replaced, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, r"owned_memory_size=0x170000000.*0xb8000000"):
                gate.validate_adt_gate(
                    adt_bytes=self.real_adt_bytes,
                    dts_path=DTS,
                    board_toml_path=bad_toml,
                )

    def test_missing_arm_io_wlan_fails(self) -> None:
        tree = copy.deepcopy(self.real_adt_tree)
        arm_io = tree.lookup("/arm-io")
        self.assertIsNotNone(arm_io)
        before = len(arm_io.children)
        arm_io.children = [c for c in arm_io.children if c.name != "wlan"]
        self.assertEqual(len(arm_io.children), before - 1)
        mutated = gate.serialize_adt(tree)
        with self.assertRaisesRegex(ValueError, r"/arm-io/wlan.*missing"):
            gate.validate_adt_gate(adt_bytes=mutated, dts_path=DTS, board_toml_path=BOARD_TOML)

    def test_panic_fastboot_boot_arg_and_hooks(self) -> None:
        pkg = _load_module("enuma_pkg", DEVICE / "profiles/enuma/package.py")
        # Default-ON with zero BOOT_ARGS overhead (no enuma-panic-fastboot=1 in KERNEL_ARGS).
        self.assertNotIn("enuma-panic-fastboot=1", pkg.KERNEL_ARGS)
        self.assertNotIn("enuma-panic-fastboot=1", pkg.PERF_OMIT_KERNEL_ARGS)

        pe_init = _load_module("enuma_pe_init", DEVICE / "profiles/enuma/pe-init-object.py")
        dbg = _load_module("enuma_debug", DEVICE / "profiles/enuma/debug-object.py")

        pe_src = (
            pe_init.SOURCE.read_text(encoding="utf-8")
            if pe_init.SOURCE.is_file()
            else (
                "void\nPE_init_platform(boolean_t vm_initialized, void *args)\n{\n"
                "\tif (!vm_initialized) {\n"
                "\t} else {\n\t\tpe_arm_init_interrupts(args);\n\t\tpe_arm_init_debug(args);\n\t}\n}\n"
            )
        )
        staged_pe = pe_init.stage_panic_fastboot(pe_src)
        self.assertIn("static uint32_t enuma_panic_fastboot_enabled = 1u;", staged_pe)
        self.assertIn('PE_parse_boot_argn("enuma-panic-fastboot", &mode, sizeof(mode)) && mode == 0u', staged_pe)
        self.assertIn("struct enuma_panic_spmi_premap enuma_panic_spmi_premap = { 0 };", staged_pe)
        self.assertIn("enuma_panic_spmi_write_pon_magic();", staged_pe)
        self.assertIn("__atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE)", staged_pe)
        self.assertIn("enuma_panic_fastboot_init();", staged_pe)
        self.assertIn("enuma_panic_fastboot_reboot(void)", staged_pe)
        self.assertIn("0x146BF000ULL", staged_pe)
        self.assertIn("0x77665500u", staged_pe)
        self.assertIn("0xC2000901ULL", staged_pe)
        self.assertIn("0x0C264000ULL", staged_pe)
        self.assertIn("0x84000009ULL", staged_pe)
        self.assertIn("smc #0", staged_pe)

        usb_cdc = (DEVICE / "package/usb/EnumaUsbCdc.cpp").read_text(encoding="utf-8")
        self.assertIn("init_panic_spmi_premap();", usb_cdc)
        self.assertIn("ENUMA_PON_PPID                 0x008u", usb_cdc)
        self.assertIn("ENUMA_PON_SOFT_RB_SPARE        0x8Fu", usb_cdc)
        self.assertIn("ENUMA_PON_REASON_BOOTLOADER    0x04u", usb_cdc)
        self.assertIn("__atomic_store_n(&enuma_panic_spmi_premap.ready, 1u, __ATOMIC_RELEASE)", usb_cdc)

        if dbg.SOURCE.is_file():
            staged_dbg = dbg.stage_panic_fastboot(dbg.stage(dbg.SOURCE.read_text(encoding="utf-8")))
            self.assertEqual(staged_dbg.count("enuma_panic_fastboot_reboot();"), 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
