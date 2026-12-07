#!/usr/bin/env python3
"""Run the existing XNU header generator with a fixed private environment."""

import argparse
import importlib.util
from pathlib import Path
import subprocess
import sys


DEVICE = Path(__file__).resolve().parents[2]
CORE = DEVICE / "scripts/enuma-core-node-20261202.py"
SPEC = importlib.util.spec_from_file_location("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
xnu = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(xnu)


def build(output):
    output = output.resolve()
    work = output.parent / "headers-work"
    env = xnu.build_environment(work)
    xnu.check_perl(Path("/usr/bin/perl"))
    subprocess.run([sys.executable, "-B", str(CORE), "headers", "--output", str(output)],
                   env=env, check=True)
    xnu.check_perl(Path("/usr/bin/perl"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    build(parser.parse_args().output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
