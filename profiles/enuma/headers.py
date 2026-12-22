#!/usr/bin/env python3
"""Run the existing XNU header generator with a fixed private environment."""

import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys


DEVICE = Path(__file__).resolve().parents[2]
CORE = DEVICE / "scripts/enuma-core-node-20261202.py"
TOOL = Path("/opt/unixnu-linux")
VERSION_DATE = "Mon Nov  9 22:58:06 CST 2026"
VERSION_OBJROOT = "ios-obj/DEVELOPMENT_ARM64_BCM2837"
PERL_SHA256 = "5534c6e3504dbbbd47600f4380e2103e62e8e833c3fb159fb7d2b98b4534c6cb"


def check_perl(path):
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != PERL_SHA256:
        raise ValueError(f"Perl tool digest changed: {path}")


def build_environment():
    env = dict(os.environ)
    env.update(PATH=f"{TOOL}/CommandLineTools/usr/bin:{TOOL}/bin:/usr/local/bin:/usr/bin:/bin",
               LC_ALL="C", TZ="UTC", PYTHONDONTWRITEBYTECODE="1",
               KERNEL_BUILD_DATE=VERSION_DATE, KERNEL_BUILD_OBJROOT=VERSION_OBJROOT)
    return env


def build(output):
    output = output.resolve()
    env = build_environment()
    check_perl(Path("/usr/bin/perl"))
    subprocess.run([sys.executable, "-B", str(CORE), "headers", "--output", str(output)],
                   env=env, check=True)
    check_perl(Path("/usr/bin/perl"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    build(parser.parse_args().output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
