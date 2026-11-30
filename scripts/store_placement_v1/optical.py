# SPDX-License-Identifier: BSD-2-Clause-Patent
"""EGO1 optical frames; bytes are evidence only, never a grant."""
from collections import Counter
from dataclasses import dataclass
from hashlib import sha256
from math import ceil
import struct
import subprocess
from zlib import crc32

import cv2 as cv
import numpy as np

from . import gpt_bundle as gb
from .gpt import require

WIDTH, HEIGHT = 96, 72
WIRE, CHUNK = 704, 664
HEADER = struct.Struct('<4sHH16sIHH')
U32 = struct.Struct('<I')
Y, X = np.indices((HEIGHT, WIDTH))
DATA = np.s_[4:-4, 4:-4]
MASK = (X[DATA] + Y[DATA]) % 2
MARKER = ((Y == 3) | (Y == HEIGHT - 4) | (X == 3) | (X == WIDTH - 4))
MARKER &= (X >= 3) & (Y >= 3) & (X < WIDTH - 3) & (Y < HEIGHT - 3)
PATTERN = np.select([Y == 3, Y == HEIGHT - 4, X == 3, X == WIDTH - 4],
                    [X % 3 != 0, X % 5 < 2, Y % 4 < 2, Y % 7 < 3]).astype(bool)
QUIET = (X < 2) | (Y < 2) | (X >= WIDTH - 2) | (Y >= HEIGHT - 2)


class Rejected(ValueError):
    pass


@dataclass(frozen=True)
class Receipt:
    tag: bytes
    length: int
    digest: bytes

    def __post_init__(self):
        require(len(self.tag) == 16 and any(self.tag) and len(self.digest) == 32 and
                gb.HEADER <= self.length <= gb.MAX_BYTES, 'invalid independent receipt')

    @property
    def count(self):
        return ceil(self.length / CHUNK)


def encode(blob, index):
    length = len(blob)
    count = ceil(length / CHUNK)
    require(gb.HEADER <= length <= gb.MAX_BYTES and 0 <= index < count, 'optical encode extent')
    payload = blob[index * CHUNK:(index + 1) * CHUNK]
    head = HEADER.pack(b'EGO1', index, count, blob[96:112], length, len(payload), 0)
    frame = head + U32.pack(crc32(head)) + payload.ljust(CHUNK, b'\0')
    return frame + U32.pack(crc32(frame))


def parse(raw):
    if len(raw) != WIRE:
        raise Rejected('wire_length')
    if U32.unpack_from(raw, 32)[0] != crc32(raw[:32]):
        raise Rejected('header_crc')
    magic, index, count, tag, length, useful, reserved = HEADER.unpack_from(raw)
    if (magic != b'EGO1' or not any(tag) or reserved or not gb.HEADER <= length <= gb.MAX_BYTES
            or count != ceil(length / CHUNK) or index >= count
            or useful != min(length - index * CHUNK, CHUNK)):
        raise Rejected('header_fields')
    if U32.unpack_from(raw, 700)[0] != crc32(raw[:700]):
        raise Rejected('frame_crc')
    if any(raw[36 + useful:700]):
        raise Rejected('frame_padding')
    return index, tag, length, raw[36:36 + useful]


def modules(raw):
    cells = QUIET | (MARKER & PATTERN)
    cells[DATA] = np.unpackbits(np.frombuffer(raw, np.uint8)).reshape(MASK.shape) ^ MASK
    return cells.astype(np.uint8) * 255


def _quads(gray):
    _, black = cv.threshold(gray, 0, 255, cv.THRESH_BINARY_INV | cv.THRESH_OTSU)
    contours, _ = cv.findContours(black, cv.RETR_LIST, cv.CHAIN_APPROX_NONE)
    # Minimum 3 camera pixels per cell for localization; nominal capture is >=5.
    for contour in sorted(contours, key=cv.contourArea, reverse=True):
        if cv.contourArea(contour) < 92 * 68 * 3**2:
            break
        quad = cv.approxPolyDP(contour, 0.012 * cv.arcLength(contour, True), True)
        if len(quad) == 4 and cv.isContourConvex(quad):
            p = quad.reshape(4, 2).astype(np.float32)
            if np.linalg.norm(p - np.roll(p, 1, axis=0), axis=1).min() >= 68 * 3:
                sides = []
                points = contour.reshape(-1, 2).astype(np.float32)
                for a, b in zip(p, np.roll(p, -1, axis=0)):
                    u = (b - a) / np.linalg.norm(b - a)
                    d = points - a
                    along = (d @ u) / np.linalg.norm(b - a)
                    normal = d @ np.array([-u[1], u[0]], dtype=np.float32)
                    edge = points[(along > 0.08) & (along < 0.92) & (np.abs(normal) < 4)]
                    if len(edge) < 20:
                        break
                    dx, dy, x, y = cv.fitLine(edge, cv.DIST_HUBER, 0, 0.01, 0.01).ravel()
                    sides.append(np.cross((x, y, 1), (x + dx, y + dy, 1)))
                if len(sides) == 4:
                    corners = np.cross(np.roll(sides, 1, axis=0), sides)
                    if np.all(np.abs(corners[:, 2]) > 0.001):
                        yield (corners[:, :2] / corners[:, 2:]).astype(np.float32)
                yield p


_SCALE = 4
_CORNERS = _SCALE * np.float32([[2, 2], [94, 2], [94, 70], [2, 70]]) - 0.5
_BLEND = np.linspace(0, 1, WIDTH)[None, :]


def decode_image(gray):
    reason = 'locate'
    for quad in _quads(gray):
        # RETR_LIST contours may have either winding; only calibrated orientations pass.
        for winding in (quad, quad[::-1]):
            for corner in range(4):
                matrix = cv.getPerspectiveTransform(np.roll(winding, corner, axis=0), _CORNERS)
                grid = cv.warpPerspective(gray, matrix, (WIDTH * _SCALE, HEIGHT * _SCALE))
                samples = grid.reshape(HEIGHT, _SCALE, WIDTH, _SCALE)[:, 1:3, :, 1:3].mean((1, 3))
                black = samples[3:-3, [2, -3]]
                white = samples[3:-3, [1, -2]]
                if np.percentile(white - black, 10) < 35:
                    continue
                sides = (white + black) / 2
                # Suppress single-row exposure artifacts on the calibration stripes.
                sides = cv.medianBlur(np.pad(sides, ((3, 3), (0, 0)), mode='edge').astype(np.float32), 5)
                threshold = sides[:, :1] * (1 - _BLEND) + sides[:, 1:] * _BLEND
                bits = samples > threshold
                if np.mean(bits[MARKER] != PATTERN[MARKER]) > 0.03:
                    continue
                raw = np.packbits(bits[DATA] ^ MASK).tobytes()
                try:
                    return parse(raw)
                except Rejected as exc:
                    reason = str(exc)
    raise Rejected(reason)


class Assembly:
    def __init__(self, receipt):
        self.receipt = receipt
        self.parts = {}
        self.rejected = Counter()
        self.conflict = False
        self.observed = 0

    def add_image(self, gray):
        self.observed += 1
        try:
            if gray is None:
                raise Rejected('image_read')
            index, tag, length, chunk = decode_image(gray)
            if tag != self.receipt.tag:
                raise Rejected('foreign_run')
            if length != self.receipt.length:
                raise Rejected('foreign_length')
            if index in self.parts:
                if self.parts[index] != chunk:
                    self.conflict = True
                    raise Rejected('conflicting_frame')
                raise Rejected('duplicate')
            self.parts[index] = chunk
        except Rejected as exc:
            self.rejected[str(exc)] += 1

    def report(self):
        return dict(observed=self.observed, expected=self.receipt.count,
                    accepted=sorted(self.parts), rejected=dict(self.rejected),
                    missing=sorted(set(range(self.receipt.count)) - self.parts.keys()))

    def finish(self, inputs, *, historical=False):
        require(not self.conflict, 'conflicting CRC-valid frames')
        require(len(self.parts) == self.receipt.count, 'missing optical frames')
        blob = b''.join(self.parts[i] for i in range(self.receipt.count))
        require(len(blob) == self.receipt.length and sha256(blob).digest() == self.receipt.digest,
                'optical package length/SHA-256 mismatch')
        checked = gb.verify(blob, **inputs)
        require(checked.run_tag == self.receipt.tag, 'optical package run tag mismatch')
        source = gb.Source.HISTORICAL_FIXTURE if historical else gb.Source.MAINTENANCE_REPORTED
        require(checked.source is source, 'optical package source mismatch')
        return blob, checked


def video_images(path, ffmpeg='ffmpeg'):
    command = [ffmpeg, '-nostdin', '-loglevel', 'error', '-protocol_whitelist', 'file,pipe',
               '-format_whitelist', 'mov,matroska,avi,mpegts', '-i', str(path),
               '-map', '0:v:0', '-fps_mode', 'passthrough', '-f', 'image2pipe',
               '-pix_fmt', 'gray', '-c:v', 'pgm', '-threads', '1', 'pipe:1']
    with subprocess.Popen(command, stdout=subprocess.PIPE) as proc:
        try:
            while magic := proc.stdout.readline(32):
                require(magic == b'P5\n', 'ffmpeg PGM signature')
                width, height = map(int, proc.stdout.readline(32).split())
                require(0 < width <= 4096 and 0 < height <= 4096 and
                        proc.stdout.readline(32) == b'255\n', 'ffmpeg PGM geometry')
                data = proc.stdout.read(width * height)
                require(len(data) == width * height, 'ffmpeg truncated frame')
                yield np.frombuffer(data, np.uint8).reshape(height, width)
            require(proc.wait() == 0, 'ffmpeg extraction failed')
        finally:
            if proc.poll() is None:
                proc.kill()
