#!/usr/bin/env python3
"""Rebuild bsd/kern/kern_memorystatus.o with a floor on positive per-process jetsam memlimits.

Ports nuwa-jetsam-min-memlimit.patch from pubglite55/UniXNU-nuwa (commit 2b6a816,
APSL-2.0 XNU patch) so daemons such as iconservicesagent are not repeatedly killed
with REASON_JETSAM_PERPROCESSLIMIT (ns=1 code=0x7) on 210 GiB + 1536x2458 under Settings.
Configurable via boot-arg jetsam-min-mb=<MB> (default 128, 0 disables).
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/kern_memorystatus.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("kern_memorystatus source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    text = replace_once(
        text,
        "__private_extern__ void\nmemorystatus_init(void)\n{\n",
        "/*\n"
        " * Ported from pubglite55/UniXNU-nuwa (nuwa-jetsam-min-memlimit.patch, 2b6a816):\n"
        " * floor positive per-process memlimits to avoid iconservicesagent/daemon\n"
        " * jetsam crash-loops (REASON_JETSAM_PERPROCESSLIMIT). Override via jetsam-min-mb=<MB>.\n"
        " */\n"
        "static int32_t memorystatus_min_memlimit_mb = 128;\n\n"
        "__private_extern__ void\nmemorystatus_init(void)\n{\n",
    )
    text = replace_once(
        text,
        "\tmemorystatus_sysproc_aging_aggr_pages = (unsigned int)MEMSTAT_PERCENT_TOTAL_PAGES(MEMORYSTATUS_AGGR_SYSPROC_AGING_PERCENTAGE);\n",
        "\tPE_parse_boot_argn(\"jetsam-min-mb\", &memorystatus_min_memlimit_mb,\n"
        "\t    sizeof(memorystatus_min_memlimit_mb));\n\n"
        "\tmemorystatus_sysproc_aging_aggr_pages = (unsigned int)MEMSTAT_PERCENT_TOTAL_PAGES(MEMORYSTATUS_AGGR_SYSPROC_AGING_PERCENTAGE);\n",
    )
    text = replace_once(
        text,
        "\t\t/*\n"
        "\t\t * Initialize the active limit variants for this process.\n"
        "\t\t */\n"
        "\t\tSET_ACTIVE_LIMITS_LOCKED(p, memlimit_active, memlimit_active_is_fatal);\n",
        "\t\tif (memorystatus_min_memlimit_mb > 0) {\n"
        "\t\t\tif (memlimit_active > 0 && memlimit_active < memorystatus_min_memlimit_mb) {\n"
        "\t\t\t\tmemlimit_active = memorystatus_min_memlimit_mb;\n"
        "\t\t\t}\n"
        "\t\t\tif (memlimit_inactive > 0 && memlimit_inactive < memorystatus_min_memlimit_mb) {\n"
        "\t\t\t\tmemlimit_inactive = memorystatus_min_memlimit_mb;\n"
        "\t\t\t}\n"
        "\t\t}\n\n"
        "\t\t/*\n"
        "\t\t * Initialize the active limit variants for this process.\n"
        "\t\t */\n"
        "\t\tSET_ACTIVE_LIMITS_LOCKED(p, memlimit_active, memlimit_active_is_fatal);\n",
    )
    text = replace_once(
        text,
        "\t/*\n"
        "\t * Store the active limit variants in the proc.\n"
        "\t */\n"
        "\tSET_ACTIVE_LIMITS_LOCKED(p, p_entry->memlimit_active, p_entry->memlimit_active_attr);\n"
        "\n"
        "\t/*\n"
        "\t * Store the inactive limit variants in the proc.\n"
        "\t */\n"
        "\tSET_INACTIVE_LIMITS_LOCKED(p, p_entry->memlimit_inactive, p_entry->memlimit_inactive_attr);\n",
        "\tint32_t active_limit = p_entry->memlimit_active;\n"
        "\tint32_t inactive_limit = p_entry->memlimit_inactive;\n"
        "\tif (memorystatus_min_memlimit_mb > 0) {\n"
        "\t\tif (active_limit > 0 && active_limit < memorystatus_min_memlimit_mb) {\n"
        "\t\t\tactive_limit = memorystatus_min_memlimit_mb;\n"
        "\t\t}\n"
        "\t\tif (inactive_limit > 0 && inactive_limit < memorystatus_min_memlimit_mb) {\n"
        "\t\t\tinactive_limit = memorystatus_min_memlimit_mb;\n"
        "\t\t}\n"
        "\t}\n"
        "\n"
        "\t/*\n"
        "\t * Store the active limit variants in the proc.\n"
        "\t */\n"
        "\tSET_ACTIVE_LIMITS_LOCKED(p, active_limit, p_entry->memlimit_active_attr);\n"
        "\n"
        "\t/*\n"
        "\t * Store the inactive limit variants in the proc.\n"
        "\t */\n"
        "\tSET_INACTIVE_LIMITS_LOCKED(p, inactive_limit, p_entry->memlimit_inactive_attr);\n",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "kern_memorystatus.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "kern_memorystatus.o")
    argv.extend(("-Wno-sign-conversion", "-iquote", str(header_dir / "source/bsd/kern")))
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
