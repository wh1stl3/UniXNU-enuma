#!/usr/bin/env python3
"""Link the real second-pass kernel without bootstrap placeholder objects."""

import argparse
import importlib.util
import json
from pathlib import Path
import subprocess
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_bootstrap_link", DEVICE / "profiles/enuma/bootstrap-link.py")
bootstrap = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bootstrap)
EXTERNAL_GROUPS = ("cc", "firehose", "corecrypto", "arm", "support", "pthread",
                   "mockfs", "verified", "board", "pmgr", "display", "hid",
                   "gpu", "board_drivers")


def command(args, root, filelist):
    meta = root / "metadata"
    named = bootstrap.named
    force = lambda path: "-Wl,-force_load," + str(path)
    return [
        bootstrap.CLANGXX, *bootstrap.FLAGS, "-Wl,-oso_prefix," + str(root) + "/",
        "-Wl,-alias_list," + str(meta / "all-alias.exp"),
        "-Wl,-sectcreate,__LINKINFO,__symbolsets," + str(meta / "symbolsets.plist"),
        "-Wl,-segprot,__LINKINFO,r--,r--", str(named(args.cc, "libcc_kext.a")),
        "-filelist", str(filelist), *(str(meta / name) for name in bootstrap.METADATA[2:]),
        "-o", str(args.output / "native.macho"),
        str(named(args.firehose, "libfirehose_kernel.a")),
        str(named(args.corecrypto, "libcorecrypto_kernel_noasm-namespaced.a")),
        force(named(args.arm, "libArmDTPlatform.a")), force(named(args.arm, "libArmCpu.a")),
        force(named(args.support, "libShengUfs.a")), force(named(args.arm, "libSoftwareAES.a")),
        force(named(args.support, "libRamBlock.a")), force(named(args.pthread, "libpthread_kernel.a")),
        force(named(args.mockfs, "libmockfs_fixture.a")),
        force(named(args.pmgr, "libShengPlatformPower.a")),
        "-Wl,-map," + str(args.output / "native-link.map"),
        force(named(args.verified, "libVerifiedRootDependencies.a")),
        str(named(args.board, "EnumaUfsOwnerQuery.o")),
        force(named(args.display, "libEnumaGopLegacy.a")),
        force(named(args.support, "libAppleKeyStoreState.a")),
        force(named(args.board, "libEnumaBootWatchdogPolicy.a")),
        force(named(args.hid, "libShengHidInputStandin.a")),
        force(named(args.gpu, "libEnumaGpu.a")),
        force(named(args.board_drivers, "libEnumaBoardDrivers.a")),
    ]


def build(args):
    args.output.mkdir()
    root = args.output.resolve() / "inputs"
    root.mkdir()
    filelist = bootstrap.stage(args.xnu, args.ordered, args.support, root)
    staged = bootstrap.stage_external(args, root, EXTERNAL_GROUPS)
    argv = command(staged, root, filelist)
    result = subprocess.run(argv, cwd=args.output, capture_output=True, text=True)
    (args.output / "link.log").write_text(result.stdout + result.stderr)
    if result.returncode:
        first = next((line for line in (result.stdout + result.stderr).splitlines()
                      if "error:" in line.lower() or "undefined symbols" in line.lower()),
                     f"exit {result.returncode}")
        raise ValueError(f"final native link: {first}; log: {args.output / 'link.log'}")
    image = args.output / "native.macho"
    undefined = subprocess.check_output([bootstrap.NM, "-u", image], text=True)
    if undefined.strip():
        raise ValueError("final native has undefined symbols: " + undefined.splitlines()[0])
    bootstrap.verify_no_temp_paths(image, (str(root),))
    report = {"scope": "second-pass-native", "bootstrap_placeholders_included": False,
              "release_allowed": False, "sha256": bootstrap.sha(image),
              "object_count": len(filelist.read_text().splitlines()), "command": argv,
              "undefined_including_weak": 0}
    (args.output / "final.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    for name, count in (("xnu", 3), ("ordered", 3), ("support", 31), ("cc", 2),
                        ("firehose", 4), ("corecrypto", 4), ("arm", 8), ("pthread", 2),
                        ("mockfs", 5), ("verified", 2), ("board", 4), ("pmgr", 3),
                        ("display", 3), ("hid", 3), ("gpu", 2), ("board-drivers", 1)):
        parser.add_argument("--" + name, required=True, type=Path, nargs=count)
    args = parser.parse_args()
    try:
        build(args)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
