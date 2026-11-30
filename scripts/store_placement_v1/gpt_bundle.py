# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Bounded maintenance GPT evidence container; never a store or signing credential."""
from dataclasses import dataclass
from enum import IntEnum
from hashlib import sha256, sha384
import struct

from . import gpt
from .gpt import require
from .placement import anchor_digest, root_layout

MAGIC = b'ENUGPTR1'
VERSION = 1
HEADER = 512
LIMITS = (gpt.BLOCK, 128 * 128, gpt.BLOCK, 128 * 128)
MAX_BYTES = HEADER + sum(LIMITS)
SLOT_BYTES = 11 * gpt.BLOCK
ACQUISITION_COMPLETE = 1
OFFLINE_NO_GRANT = 1
_FIXED = struct.Struct('<8sHHIIIIQIIIQQ')
_ENTRY = struct.Struct('<QII')
_DIR = 112
_FIELDS = (('media', 176, 32), ('gpt', 208, 32), ('root', 240, 32),
           ('os', 272, 48), ('systemos', 320, 48), ('packed', 368, 32), ('seed', 400, 32))
_NAMES = ('primary header', 'primary entries', 'backup header', 'backup entries')


class Source(IntEnum):
    HISTORICAL_FIXTURE = 1
    MAINTENANCE_REPORTED = 2


@dataclass(frozen=True)
class Bundle:
    source: Source
    run_tag: bytes
    lun: int
    last_lba: int
    block_bytes: int
    media_id: bytes
    packed_bytes: int
    seed_logical_bytes: int
    parts: tuple[tuple[int, bytes], ...]
    receipt: dict[str, bytes]


@dataclass(frozen=True)
class CheckedBundle:
    source: Source
    run_tag: bytes
    userdata: tuple[int, int]
    gpt_sha256: bytes


def _validate_layout(bundle):
    require(isinstance(bundle.source, Source), 'GPT bundle source')
    require(type(bundle.run_tag) is bytes and len(bundle.run_tag) == 16 and any(bundle.run_tag),
            'GPT bundle run tag')
    require(bundle.lun == 0, 'GPT bundle LU')
    total = gpt.lu_blocks(bundle.last_lba, bundle.block_bytes)
    require(32 <= bundle.packed_bytes <= 256 * 1024**2 and
            gpt.BLOCK <= bundle.seed_logical_bytes <= 1 << 31 and
            bundle.seed_logical_bytes % gpt.BLOCK == 0, 'GPT bundle seed sizes')
    require(type(bundle.media_id) is bytes and len(bundle.media_id) == 32 and any(bundle.media_id),
            'GPT bundle media ID')
    require(bundle.receipt.keys() == {name for name, _, _ in _FIELDS} and
            all(type(bundle.receipt[name]) is bytes and len(bundle.receipt[name]) == size
                and any(bundle.receipt[name]) for name, _, size in _FIELDS), 'GPT bundle receipt digests')
    require(bundle.receipt['media'] == bundle.media_id, 'GPT bundle media receipt mismatch')
    require(len(bundle.parts) == len(LIMITS), 'GPT bundle segment count')
    for (lba, raw), limit, name in zip(bundle.parts, LIMITS, _NAMES):
        require(type(raw) is bytes and (92 if limit == gpt.BLOCK else 128) <= len(raw) <= limit,
                f'GPT bundle {name} length')
        gpt.read10_extent(lba, (len(raw) + gpt.BLOCK - 1) // gpt.BLOCK, total)
    return total


def encode(bundle):
    _validate_layout(bundle)
    result = bytearray(HEADER)
    for i, (lba, raw) in enumerate(bundle.parts):
        _ENTRY.pack_into(result, _DIR + i * _ENTRY.size, lba, len(result), len(raw))
        result.extend(raw)
    _FIXED.pack_into(result, 0, MAGIC, VERSION, HEADER, len(result), bundle.source, bundle.lun,
                     bundle.block_bytes, bundle.last_lba, ACQUISITION_COMPLETE, OFFLINE_NO_GRANT, 0,
                     bundle.packed_bytes, bundle.seed_logical_bytes)
    result[64:96], result[96:112] = bundle.media_id, bundle.run_tag
    for name, offset, size in _FIELDS:
        result[offset:offset + size] = bundle.receipt[name]
    return bytes(result)


def decode(blob):
    require(type(blob) is bytes and HEADER <= len(blob) <= MAX_BYTES, 'GPT bundle size')
    (magic, version, header, length, source, lun, block, last, status, terminal, reserved,
     packed_bytes, logical_bytes) = _FIXED.unpack_from(blob)
    require((magic, version, header, length) == (MAGIC, VERSION, HEADER, len(blob)), 'GPT bundle framing')
    require(status == ACQUISITION_COMPLETE and terminal == OFFLINE_NO_GRANT,
            'GPT bundle receipt not complete/no-grant')
    require(not reserved and not any(blob[432:HEADER]), 'GPT bundle reserved bytes')
    require(source in (Source.HISTORICAL_FIXTURE, Source.MAINTENANCE_REPORTED), 'GPT bundle source')
    cursor = HEADER
    parts = []
    for i, limit in enumerate(LIMITS):
        lba, offset, length = _ENTRY.unpack_from(blob, _DIR + i * _ENTRY.size)
        require(offset == cursor and 0 < length <= min(limit, len(blob) - cursor), 'GPT bundle segment extent')
        cursor += length
        parts.append((lba, blob[offset:cursor]))
    require(cursor == len(blob), 'GPT bundle trailing bytes')
    bundle = Bundle(Source(source), blob[96:112], lun, last, block, blob[64:96],
                    packed_bytes, logical_bytes, tuple(parts),
                    {name: blob[offset:offset + size] for name, offset, size in _FIELDS})
    _validate_layout(bundle)
    return bundle


def _check_gpt(bundle):
    total = gpt.lu_blocks(bundle.last_lba, bundle.block_bytes)
    reads = {}
    for index, lba in ((0, 1), (2, bundle.last_lba)):
        head_lba, head = bundle.parts[index]
        require(head_lba == lba, f'GPT bundle {_NAMES[index]} LBA')
        require(len(head) == struct.unpack_from('<I', head, 12)[0],
                f'GPT bundle {_NAMES[index]} declared length')
        fields = gpt.header(head, lba, total)
        table_lba, table = bundle.parts[index + 1]
        require(table_lba == fields['table'], f'GPT bundle {_NAMES[index + 1]} LBA')
        require(len(table) == fields['table_bytes'], f'GPT bundle {_NAMES[index + 1]} declared length')
        reads[lba, 1] = head.ljust(gpt.BLOCK, b'\0')
        reads[table_lba, fields['blocks']] = table.ljust(fields['blocks'] * gpt.BLOCK, b'\0')
    _, user, digest = gpt.snapshot(lambda lba, count: reads.get((lba, count)), total)
    require(digest == bundle.receipt['gpt'], 'GPT bundle receipt digest mismatch')
    return (user['start'], user['end']), digest


def verify(blob, *, media_id, root_block, os_policy, systemos_policy, packed_seed,
           packed_format, crypto, anchor):
    """Compare a package to independent host inputs, not to a current device session."""
    bundle = decode(blob)
    userdata, digest = _check_gpt(bundle)
    r = bundle.receipt
    require(bundle.media_id == media_id, 'GPT bundle independent media mismatch')
    require(type(root_block) is bytes and len(root_block) == gpt.BLOCK and r['root'] == sha256(root_block).digest(),
            'GPT bundle SHNGROOT digest mismatch')
    _, windows = root_layout(root_block, userdata[1] - userdata[0])
    anchor_digest(anchor)
    identities = set()
    for key, role, policy in (('os', b'OS', os_policy), ('systemos', b'SystemOS', systemos_policy)):
        require(type(policy) is bytes and r[key] == sha384(policy).digest(), f'GPT bundle {key} envelope digest mismatch')
        size, identity, image = crypto.root_identity(policy, anchor)
        require((size, image) == windows[role] and any(identity) and identity not in identities,
                f'GPT bundle {key} policy/window mismatch')
        identities.add(identity)
    require(type(packed_seed) is bytes and len(packed_seed) == bundle.packed_bytes and
            r['packed'] == sha256(packed_seed).digest(), 'GPT bundle packed seed mismatch')
    size, extents = packed_format.regions(packed_seed)
    require(size == bundle.seed_logical_bytes and r['seed'] == bytes.fromhex(packed_format.logical_hash(size, extents)),
            'GPT bundle logical seed mismatch')
    return CheckedBundle(bundle.source, bundle.run_tag, userdata, digest)


def verify_slot(slot, *, expected_run_tag, expected_length, expected_sha256, **inputs):
    """Check a simulated/recovered slot with length, tag and digest from outside the slot."""
    require(type(slot) is bytes and len(slot) == SLOT_BYTES, 'GPT slot read size')
    require(type(expected_length) is int and HEADER <= expected_length <= MAX_BYTES and
            struct.unpack_from('<I', slot, 12)[0] == expected_length, 'GPT slot length mismatch')
    require(type(expected_run_tag) is bytes and len(expected_run_tag) == 16 and any(expected_run_tag)
            and slot[96:112] == expected_run_tag, 'GPT slot run tag mismatch')
    require(not any(slot[expected_length:]), 'GPT slot nonzero tail')
    blob = slot[:expected_length]
    require(type(expected_sha256) is bytes and expected_sha256 == sha256(blob).digest(),
            'GPT slot package digest mismatch')
    require(decode(blob).source is Source.MAINTENANCE_REPORTED, 'GPT slot historical fixture')
    return verify(blob, **inputs)
