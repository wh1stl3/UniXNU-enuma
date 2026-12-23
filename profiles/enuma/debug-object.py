#!/usr/bin/env python3
"""Rebuild the candidate's existing panic observer from pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "osfmk/kern/debug.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text):
    anchor = "\t/* call machine-layer panic handler */"
    if text.count(anchor) != 1:
        raise ValueError("panic observer source anchor differs")
    capture = (
        "char enuma_panic_str[512] = {0};\n"
        "uint32_t enuma_panic_cpu = 0;\n"
        "uint64_t enuma_panic_caller = 0;\n"
        "uint32_t enuma_panic_str_valid = 0;\n"
    )
    top_anchor = "void\npanic_trap_to_debugger("
    if text.count(top_anchor) != 1:
        raise ValueError("panic capture top anchor differs")
    text = text.replace(top_anchor, capture + "\n" + top_anchor, 1)
    hook = (
        "\textern void enuma_bp_panic(void);\n"
        "\tenuma_bp_panic();\n"
        "\tif (__atomic_exchange_n(&enuma_panic_str_valid, 1u, __ATOMIC_ACQ_REL) == 0u) {\n"
        "\t\tenuma_panic_cpu = (uint32_t)cpu_number();\n"
        "\t\tenuma_panic_caller = (uint64_t)panic_caller;\n"
        "\t\tif (panic_format_str != NULL && panic_args != NULL) {\n"
        "\t\t\tva_list _ap;\n"
        "\t\t\tva_copy(_ap, *panic_args);\n"
        "#pragma clang diagnostic push\n"
        "#pragma clang diagnostic ignored \"-Wformat-nonliteral\"\n"
        "\t\t\tvsnprintf(enuma_panic_str, sizeof(enuma_panic_str), panic_format_str, _ap);\n"
        "#pragma clang diagnostic pop\n"
        "\t\t\tva_end(_ap);\n"
        "\t\t} else if (panic_format_str != NULL) {\n"
        "\t\t\tstrlcpy(enuma_panic_str, panic_format_str, sizeof(enuma_panic_str));\n"
        "\t\t}\n"
        "\t}\n\n"
        + anchor
    )
    return text.replace(anchor, hook, 1)


def stage_panic_fastboot(text):
    spin_anchor = "void\npanic_spin_forever(void)\n{\n"
    reboot_anchor = "static void\nkdp_machine_reboot_type(unsigned int type, uint64_t debugger_flags)\n{\n"
    shmcon_anchor = "\t\tpanic_spin_shmcon();\n"
    for name, anchor in (("panic_spin_forever", spin_anchor),
                         ("kdp_machine_reboot_type", reboot_anchor),
                         ("panic_spin_shmcon", shmcon_anchor)):
        if text.count(anchor) != 1:
            raise ValueError(f"panic fastboot anchor differs: {name}")
    text = text.replace(
        spin_anchor,
        "extern void enuma_panic_fastboot_reboot(void);\n\n"
        + spin_anchor
        + "\tenuma_panic_fastboot_reboot();\n",
        1,
    )
    text = text.replace(
        reboot_anchor,
        reboot_anchor
        + "\tif (type == kPEPanicRestartCPU || type == kPEPanicRestartCPUNoCallouts || type == kPEHaltCPU) {\n"
        + "\t\tenuma_panic_fastboot_reboot();\n"
        + "\t}\n",
        1,
    )
    text = text.replace(
        shmcon_anchor,
        "\t\tenuma_panic_fastboot_reboot();\n"
        + shmcon_anchor,
        1,
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "debug.c"
    source.write_text(stage_panic_fastboot(stage(SOURCE.read_text())))
    cwd, argv = ipc.command(header_dir, source, output / "debug.o")
    argv.extend(("-DXNU_NATIVE_LEGACY_DISPLAY=1", "-I",
                 str(DEVICE / "candidates/bootprogress-20261125"),
                 "-iquote", str(header_dir / "source/osfmk/kern")))
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
