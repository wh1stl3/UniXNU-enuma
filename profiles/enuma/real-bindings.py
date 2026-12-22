#!/usr/bin/env python3
"""Compatibility wrapper delegating to per-node binding_<group>.py scripts."""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import binding_board
import binding_display
import binding_gpu
import binding_hid
import binding_pmgr
from bindings_common import (
    BASE,
    DEVICE,
    DONOR,
    EXTERNAL,
    compile_c,
    late_globalize,
    load,
    one,
    require,
    run,
    setup,
    sha,
)

DISPATCH = {
    "display": binding_display.main,
    "hid": binding_hid.main,
    "pmgr": binding_pmgr.main,
    "gpu": binding_gpu.main,
    "board": binding_board.main,
}
DISPLAY_SOURCE = binding_display.DISPLAY_SOURCE
HID_SOURCE = binding_hid.HID_SOURCE
HID_REVISION = binding_hid.HID_REVISION


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("group", choices=tuple(DISPATCH))
    args, rest = parser.parse_known_args(argv)
    DISPATCH[args.group](rest)


if __name__ == "__main__":
    main()
