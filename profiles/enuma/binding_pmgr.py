#!/usr/bin/env python3
"""Build the pmgr-binding ABI archive from the generated bootstrap prelink."""

import shutil
import sys
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bindings_common import BASE, DEVICE, DONOR, load, run_cli, sha


def build_pmgr(prelink, output, tree, record_path):
    pmgr = load("enuma_pmgr_builder", DEVICE / "scripts/build-enuma-platform-power.py")
    pmgr.build(SimpleNamespace(tree=tree, base=BASE, source=DEVICE / "package/ShengPlatformPower.cpp",
               compile_record=record_path, donor=DONOR, candidate=prelink[0], manifest=prelink[1],
               donor_sha256=sha(DONOR), candidate_sha256=sha(prelink[0]), manifest_sha256=sha(prelink[1])))
    built = tree / "build/sheng-platform-power"
    shutil.copyfile(built / "libShengPlatformPower.a", output / "libShengPlatformPower.a")
    shutil.copyfile(built / "original-bindings.o", output / "pmgr-bindings.o")
    shutil.copyfile(built / "build-report.json", output / "pmgr-report.json")
    shutil.copyfile(built / "contract/report.json", output / "pmgr-contract.json")
    return ("pmgr-report.json", "pmgr-contract.json")


def main(argv=None):
    run_cli(
        "pmgr",
        lambda args, _headers, tree, record_path, _record: build_pmgr(
            args.prelink, args.output, tree, record_path),
        require_prelink=True,
        description=__doc__,
        argv=argv,
    )


if __name__ == "__main__":
    main()
