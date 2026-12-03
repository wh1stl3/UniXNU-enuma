# SPDX-License-Identifier: BSD-2-Clause-Patent
from dataclasses import replace
import hashlib
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

import cv2 as cv
import numpy as np

import test_enuma_store_v1 as store
from store_placement_v1 import gpt_bundle as gb, optical as opt

ROOT = store.SCRIPTS.parent
FIXTURE = ROOT / 'out/enu-gpt-raw-v1-historical-fixture.bin'


def receipt(blob):
    return opt.Receipt(blob[96:112], len(blob), hashlib.sha256(blob).digest())


def camera(wire, index, cell=6, sigma=0.85, jpeg=45):
    rng = np.random.default_rng(index)
    image = np.repeat(np.repeat(opt.modules(wire), 16, axis=0), 16, axis=1)
    w, h = opt.WIDTH * cell, opt.HEIGHT * cell
    canvas = (w + 80, h + 80)
    corners = np.float32([[43, 24], [w + 44, 42], [w + 25, h + 40], [22, h + 28]])
    corners += rng.uniform(-4, 4, (4, 2)).astype(np.float32)
    src = np.float32([[0, 0], [image.shape[1] - 1, 0],
                      [image.shape[1] - 1, image.shape[0] - 1], [0, image.shape[0] - 1]])
    transform = cv.getPerspectiveTransform(src, corners.astype(np.float32))
    gray = cv.warpPerspective(image, transform, canvas, borderValue=18)
    x, y = np.meshgrid(np.linspace(0, 1, canvas[0]), np.linspace(0, 1, canvas[1]))
    gray = np.clip(gray * (0.82 - 0.24 * x - 0.18 * y) + 15 + 45 * x +
                   rng.normal(0, 2, gray.shape), 0, 255).astype(np.uint8)
    gray = cv.GaussianBlur(gray, (0, 0), sigma)
    ok, compressed = cv.imencode('.jpg', gray, [cv.IMWRITE_JPEG_QUALITY, jpeg])
    assert ok
    return cv.imdecode(compressed, cv.IMREAD_GRAYSCALE)


class OpticalTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cv.setNumThreads(1)
        cls.addClassCleanup(store.StoreV1Tests.doClassCleanups)
        store.StoreV1Tests.setUpClass()
        base = store.StoreV1Tests()
        if not FIXTURE.is_file():
            base.skipTest('historical optical package unavailable; restore the original '
                          'out/enu-gpt-raw-v1-historical-fixture.bin to re-enable')
        cls.historical = FIXTURE.read_bytes()
        if hashlib.sha256(cls.historical).hexdigest() != '2645edd6ca4e60e0a5fe7ebe3bc5c4404c320b1f3ccd3185920a2d0901326a53':
            raise ValueError('historical sample hash')
        try:
            historical, cls.historical_inputs = base.historical_gpt_bundle()
        except unittest.SkipTest as error:
            cls.historical_skip = str(error)
            historical = gb.decode(cls.historical)
        else:
            cls.historical_skip = None
            if gb.encode(historical) != cls.historical:
                raise ValueError('historical fixture inputs differ')

        disk = store.fixture(base.root)
        table = bytearray(b''.join(disk[i] for i in range(2, 6)))
        rng = random.Random(415)
        for i in range(2, 128):
            pos = i * 128
            table[pos:pos + 32] = rng.randbytes(32)
            struct.pack_into('<QQQ', table, pos + 32, 10 + i, 10 + i, 0)
            table[pos + 56:pos + 128] = ''.join(rng.choices('abcdefghijklmnopqrstuvwxyz', k=36)).encode('utf-16-le')
        head, backup = disk[1], disk[store.TOTAL - 1]
        # The fixture's metadata partition originally occupies all LBAs before userdata.
        struct.pack_into('<Q', table, 40, 11)
        for header in (head, backup):
            struct.pack_into('<I', header, 12, 4096)
            struct.pack_into('<I', header, 88, zlib.crc32(table))
            store.crc_header(header)
        bundle, cls.maximum_inputs = base.bundle_fixture(
            gb.Source.MAINTENANCE_REPORTED, store.TOTAL - 1,
            ((1, bytes(head)), (2, bytes(table)), (store.TOTAL - 1, bytes(backup)),
             (store.TOTAL - 5, bytes(table))), bytes(base.root), base.obs.os_policy, base.obs.systemos_policy,
            struct.pack('<8sIIQQ', b'DBRDISK1', 1, store.BLOCK, store.BLOCK, 0),
            store.load(store.BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py'),
            base.anchor, base.crypto, historical.media_id)
        cls.maximum = gb.encode(replace(bundle, run_tag=b'optical-max-tag1'))
        if len(cls.maximum) != gb.MAX_BYTES:
            raise ValueError('synthetic package is not maximum length')
        gb.verify(cls.maximum, **cls.maximum_inputs)

    def historical_case(self):
        if self.historical_skip:
            self.skipTest(self.historical_skip)
        return self.historical, self.historical_inputs, True

    def cases(self):
        try:
            historical = self.historical_case()
        except unittest.SkipTest as error:
            with self.subTest(source='historical'):
                self.skipTest(str(error))
        else:
            yield historical
        yield self.maximum, self.maximum_inputs, False

    def check_result(self, asm, blob, inputs, historical):
        print(f'{len(blob)}B {asm.report()}', flush=True)
        got, checked = asm.finish(inputs, historical=historical)
        self.assertEqual(got, blob)
        print(f'SHA-256 {receipt(blob).digest.hex()} GPT {checked.gpt_sha256.hex()}', flush=True)

    def test_c_wire_and_modules(self):
        src = '''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "optical-wire.h"
int main(void) {
    uint8_t blob[41472], wire[OPT_WIRE];
    size_t size = fread(blob, 1, sizeof(blob), stdin);
    for (unsigned n = 0; n < (size + OPT_PAYLOAD - 1) / OPT_PAYLOAD; ++n) {
        enuma_opt_encode(wire, blob, size, n);
        fwrite(wire, 1, sizeof(wire), stdout);
        for (unsigned y = 0; y < OPT_H; ++y)
            for (unsigned x = 0; x < OPT_W; ++x)
                putchar(255 * enuma_opt_white(wire, x, y));
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'wire'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-pie', '-no-pie',
                            '-I', ROOT / 'candidates/ufs-store-evidence-20261130',
                            '-', '-o', exe], input=src.encode(), check=True)
            for blob, _, _ in self.cases():
                run = subprocess.run([exe], input=blob, capture_output=True, check=True)
                expected = []
                for index in range(receipt(blob).count):
                    wire = opt.encode(blob, index)
                    expected.extend((wire, opt.modules(wire).tobytes()))
                self.assertEqual(run.stdout, b''.join(expected))

    def test_camera_sequences(self):
        for blob, inputs, historical in self.cases():
            for cell in (6, 5):
                asm = opt.Assembly(receipt(blob))
                # Two nonidentical rounds; each has missing frames, together they cover all.
                n = asm.receipt.count
                views = [(i, take) for take in range(2) for i in range(n) if i % 4 != take]
                random.Random(15).shuffle(views)
                first = camera(opt.encode(blob, 0), 0, cell)
                asm.add_image(np.rot90(first).copy())
                asm.add_image(first)
                foreign = blob[:96] + b'other-run-tag-v1' + blob[112:]
                asm.add_image(camera(opt.encode(foreign, 0), 10, cell))
                for i, take in views:
                    asm.add_image(camera(opt.encode(blob, i), i + 100 * take, cell))
                self.assertEqual(asm.rejected['foreign_run'], 1)
                self.assertGreater(asm.rejected['duplicate'], 0)
                print(f'JPEG Q45 + scale {cell} + perspective + blur 0.85 + lighting')
                self.check_result(asm, blob, inputs, historical)

    def test_c_raster(self):
        source = '''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "framebuffer.h"
#include "boot-panel.h"
static bool PE_parse_boot_argn(const char *key, unsigned *value, size_t n)
{
    (void)key; (void)value; (void)n;
    return false;
}
#include "maint-panel.inc"
#include "optical-panel.inc"
struct enuma_maint_snapshot enuma_maint_state;
static uint32_t pixels[2560][1608], copy[2560][1608];
static void paint(struct bp_framebuffer *fb, unsigned top, unsigned slot, unsigned old_slot,
                  const struct enuma_optical_frame *f, const struct enuma_optical_frame *old)
{
    struct panel_line receipt[2];
    if (slot && !old_slot) enuma_optical_receipt(f, receipt);
    for (unsigned y = top; y < top + OPT_HEIGHT; ++y)
        enuma_optical_row(fb, y, top, slot, old_slot, f, old, receipt);
}
int main(void) {
    uint8_t packet[1024] = {0};
    memcpy(packet + 96, "raster-test-tag!", 16);
    struct enuma_optical_frame a = {0}, b = {0};
    enuma_opt_encode(a.wire, packet, sizeof(packet), 0);
    enuma_opt_encode(b.wire, packet, sizeof(packet), 1);
    memset(a.digest, 0x15, sizeof(a.digest));
    memset(b.digest, 0x15, sizeof(b.digest));
    memset(pixels, 0xa5, sizeof(pixels));
    memset(copy, 0xa5, sizeof(copy));
    struct bp_framebuffer fb = {(void *)pixels, sizeof(pixels), 1600, 2560, sizeof(pixels[0])};
    const unsigned top = PANEL_ROWS * 14 * panel_scale(&fb);
    assert(top == 1344 && top + OPT_HEIGHT == 2552);
    paint(&fb, top, 1, 0, &a, NULL);
    paint(&fb, top, 2, 1, &b, &a);
    fb.base = (void *)copy;
    paint(&fb, top, 2, 0, &b, NULL);
    assert(!memcmp(copy, pixels, sizeof(pixels)));
    for (unsigned y = 0; y < 2560; ++y)
        for (unsigned x = 0; x < 1608; ++x) {
            if (y < top || y >= top + OPT_HEIGHT || x < 32 || x >= 1568)
                assert(pixels[y][x] == 0xa5a5a5a5U);
            else if (y >= top + OPT_TEXT_H)
                assert(pixels[y][x] == (enuma_opt_white(b.wire, (x - 32) / 16,
                                             (y - top - OPT_TEXT_H) / 16) ? 0xffffffU : 0));
        }
    fb.base = (void *)pixels;
    paint(&fb, top, 0, 2, NULL, &b);
    for (unsigned y = top; y < top + OPT_HEIGHT; ++y)
        for (unsigned x = 32; x < 1568; ++x)
            assert(pixels[y][x] == 0);
    return 0;
}
'''
        includes = ('candidates/ufs-store-evidence-20261130', 'candidates/bootprogress-20261125',
                    'out/bootprogress-live-wait-lsd-r13', 'out/bootprogress-display-events-20261126-r4/reference')
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / 'raster'
            subprocess.run(['cc', '-x', 'c', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-function', '-fsanitize=address,undefined', '-fno-pie', '-no-pie',
                            *('-I' + str(ROOT / name) for name in includes), '-', '-o', exe],
                           input=source.encode(), check=True)
            subprocess.run([exe], check=True)

    def test_h264_ffmpeg(self):
        ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')
        with tempfile.TemporaryDirectory(dir=ROOT / 'out') as temp:
            for data, inputs, historical in self.cases():
                asm = opt.Assembly(receipt(data))
                frames = [camera(opt.encode(data, i), i, cell=6) for i in range(asm.receipt.count)]
                path = os.path.relpath(Path(temp) / f'{len(data)}.mp4')
                h, w = frames[0].shape
                subprocess.run([ffmpeg, '-nostdin', '-loglevel', 'error', '-f', 'rawvideo', '-pixel_format',
                                'gray', '-video_size', f'{w}x{h}', '-framerate', '25', '-i', 'pipe:0',
                                '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '28', path],
                               input=b''.join(frame.tobytes() * 2 for frame in frames), check=True)
                for image in opt.video_images(path, ffmpeg):
                    asm.add_image(image)
                self.assertEqual(asm.observed, 2 * asm.receipt.count)
                self.check_result(asm, data, inputs, historical)

    def test_cli_image_sequence(self):
        blob, inputs, historical = self.historical_case()
        expected = receipt(blob)
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            images = temp / 'images'
            images.mkdir()
            for i in range(expected.count):
                self.assertTrue(cv.imwrite(str(images / f'{i:02d}.png'), camera(opt.encode(blob, i), i)))
            output, report = temp / 'package.bin', temp / 'report.json'
            args = [sys.executable, '-B', str(store.SCRIPTS / 'decode-enuma-gpt-optical.py'),
                    '--images', str(images), '--length', str(expected.length), '--sha256', expected.digest.hex(),
                    '--media-id', inputs['media_id'].hex(), '--verified-root-host',
                    str(store.StoreV1Tests.tmp / 'verified.so'), '--historical-fixture',
                    '--output', str(output), '--report', str(report)]
            for name in ('root_block', 'os_policy', 'systemos_policy', 'packed_seed', 'anchor'):
                path = temp / name
                path.write_bytes(inputs[name])
                args.extend(('--' + name.replace('_', '-'), str(path)))
            subprocess.run([*args, '--run-tag', expected.tag.hex()], check=True)
            self.assertEqual(output.read_bytes(), blob)
            self.assertEqual(json.loads(report.read_text())['verdict'], 'verified_offline')
            bad_output, bad_report = temp / 'bad.bin', temp / 'bad.json'
            args[args.index(str(output))], args[args.index(str(report))] = str(bad_output), str(bad_report)
            failed = subprocess.run([*args, '--run-tag', b'other-run-tag-v1'.hex()])
            self.assertEqual(failed.returncode, 1)
            self.assertFalse(bad_output.exists())
            self.assertEqual(json.loads(bad_report.read_text())['rejected'], {'foreign_run': expected.count})

    def test_fail_closed(self):
        blob, inputs, historical = self.historical_case()
        asm = opt.Assembly(receipt(blob))
        for i in range(asm.receipt.count):
            asm.add_image(camera(opt.encode(blob, i), i, cell=3, sigma=1.5, jpeg=20))
        print(f'severe scale 3 + blur 1.5 + JPEG Q20 {asm.report()}')
        with self.assertRaisesRegex(ValueError, 'missing optical frames'):
            asm.finish(inputs, historical=historical)
        asm = opt.Assembly(receipt(blob))
        self.assertRaisesRegex(ValueError, 'missing optical frames', asm.finish, inputs)
        wire = bytearray(opt.encode(blob, 0))
        wire[36] ^= 1
        asm.add_image(camera(wire, 0))
        self.assertEqual(asm.rejected['frame_crc'], 1)
        wire[24] ^= 1
        asm.add_image(camera(wire, 0))
        self.assertEqual(asm.rejected['header_crc'], 1)
        torn = opt.encode(blob, 0)[:400] + opt.encode(blob, 1)[400:]
        asm.add_image(camera(torn, 1))
        self.assertEqual(asm.rejected['frame_crc'], 2)
        good = [camera(opt.encode(blob, i), i) for i in range(asm.receipt.count)]
        for view in good[:-1]:
            asm.add_image(view)
        with self.assertRaisesRegex(ValueError, 'missing optical frames'):
            asm.finish(inputs, historical=historical)
        asm.add_image(good[-1])
        with self.assertRaisesRegex(ValueError, 'source mismatch'):
            asm.finish(inputs)
        with self.assertRaisesRegex(ValueError, 'media mismatch'):
            asm.finish(inputs | dict(media_id=bytes(32)), historical=historical)
        asm.receipt = replace(asm.receipt, digest=bytes(32))
        with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
            asm.finish(inputs, historical=historical)
        conflicting = blob[:600] + bytes([blob[600] ^ 1]) + blob[601:]
        asm.add_image(camera(opt.encode(conflicting, 0), 827))
        self.assertEqual(asm.rejected['conflicting_frame'], 1)
        with self.assertRaisesRegex(ValueError, 'conflicting CRC-valid frames'):
            asm.finish(inputs, historical=historical)


if __name__ == '__main__':
    unittest.main()
