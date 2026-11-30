#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Recover an ENUGPTR1 package from an EGO1 recording and verify independent inputs."""
import argparse
import importlib.util
import json
from pathlib import Path

import cv2 as cv

from store_placement_v1.optical import Assembly, Receipt, video_images
from store_placement_v1.placement import HostCrypto

BASE = Path(__file__).resolve().parents[3] / 'UniXNU'


def image_sequence(directory):
    for path in sorted(directory.iterdir()):
        if path.suffix.lower() in ('.png', '.jpg', '.jpeg', '.pgm'):
            yield cv.imread(str(path), cv.IMREAD_GRAYSCALE)


def main():
    cv.setNumThreads(1)
    parser = argparse.ArgumentParser(description=__doc__)
    capture = parser.add_mutually_exclusive_group(required=True)
    capture.add_argument('--video', type=Path)
    capture.add_argument('--images', type=Path, help='directory of PNG/JPEG/PGM frames')
    parser.add_argument('--ffmpeg', default='ffmpeg')
    parser.add_argument('--run-tag', required=True, type=bytes.fromhex)
    parser.add_argument('--length', required=True, type=int)
    parser.add_argument('--sha256', required=True, type=bytes.fromhex)
    parser.add_argument('--media-id', required=True, type=bytes.fromhex)
    for name in ('root-block', 'os-policy', 'systemos-policy', 'packed-seed', 'anchor',
                 'verified-root-host', 'output', 'report'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--historical-fixture', action='store_true', help='only accept historical source')
    a = parser.parse_args()
    try:
        assembly = Assembly(Receipt(a.run_tag, a.length, a.sha256))
    except ValueError as exc:
        parser.error(str(exc))
    if a.report.resolve() == a.output.resolve() or a.report.exists() or a.output.exists():
        parser.error('output and report must be distinct new paths')
    try:
        frames = video_images(a.video, a.ffmpeg) if a.video else image_sequence(a.images)
        for frame in frames:
            assembly.add_image(frame)
        spec = importlib.util.spec_from_file_location(
            'packed_ramdisk', BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py')
        fmt = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(fmt)
        evidence = {name: getattr(a, name).read_bytes() for name in
                    ('root_block', 'os_policy', 'systemos_policy', 'packed_seed', 'anchor')}
        blob, checked = assembly.finish(dict(evidence, media_id=a.media_id, packed_format=fmt,
                                             crypto=HostCrypto(a.verified_root_host.resolve())),
                                        historical=a.historical_fixture)
        with a.output.open('xb') as out:
            out.write(blob)
        result = dict(verdict='verified_offline', source=checked.source.name, userdata=checked.userdata,
                      gpt_sha256=checked.gpt_sha256.hex())
    except (ValueError, OSError, cv.error) as exc:
        result = dict(verdict='rejected', error=str(exc))
    with a.report.open('x', encoding='utf-8') as report:
        json.dump(dict(assembly.report(), **result, expected_run_tag=a.run_tag.hex(),
                       expected_length=a.length, expected_sha256=a.sha256.hex()), report, indent=2)
        report.write('\n')
    return result['verdict'] != 'verified_offline'


if __name__ == '__main__':
    raise SystemExit(main())
