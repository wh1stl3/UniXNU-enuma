# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors. All rights reserved.
# Read-only adaptation of UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241
# scripts/dual_sys/gpt.py:11-13,26-42,57-83. See UPSTREAM-LICENSE.
import hashlib
import struct
import uuid
import zlib

BLOCK = 4096
MAX_LBA = (1 << 32) - 1
MAX_TRANSFER = (1 << 16) - 1
MAX_U64 = (1 << 64) - 1


def require(condition, message):
    if not condition:
        raise ValueError(message)


def lu_blocks(last_lba, logical_block_bytes):
    # READ CAPACITY(10) saturates at MAX_LBA; no RC16 evidence is supported in V1.
    require(type(last_lba) is int and type(logical_block_bytes) is int and
            logical_block_bytes == BLOCK and 0 < last_lba < MAX_LBA, 'LU capacity/block size')
    return last_lba + 1


def read10_extent(lba, count, total):
    require(all(type(n) is int for n in (lba, count, total)) and
            0 < total <= MAX_LBA + 1 and 0 <= lba <= MAX_LBA and lba < total and
            0 < count <= MAX_TRANSFER and count <= total - lba and
            count - 1 <= MAX_LBA - lba, 'READ/WRITE(10) extent')
    return lba * BLOCK, count * BLOCK


def read_exact(read, lba, count, total):
    _, size = read10_extent(lba, count, total)
    data = read(lba, count)
    require(isinstance(data, bytes) and len(data) == size, 'short/non-immutable LU read')
    return data


def header(data, lba, total):
    values = struct.unpack_from('<8sIIIIQQQQ16sQIII', data)
    sig, version, length, crc, reserved, here, other, first, last, guid, table, count, width, table_crc = values
    require(sig == b'EFI PART' and version == 0x10000 and 92 <= length <= BLOCK and reserved == 0,
            'unsupported GPT header')
    check = bytearray(data[:length])
    struct.pack_into('<I', check, 16, 0)
    require(zlib.crc32(check) == crc, 'GPT header CRC mismatch')
    require(here == lba and other == (total - 1 if lba == 1 else 1), 'GPT disk geometry mismatch')
    require(width == 128 and 1 <= count <= 128, 'unsupported GPT entry geometry')
    require(1 < first <= last < total - 1, 'GPT usable range')
    # Reuse upstream's 16 KiB minimum table *reservation*. Read/hash only declared entries.
    table_bytes = count * width  # bounded before multiplication
    blocks = (table_bytes - 1) // BLOCK + 1
    reserved_blocks = max(16384 // BLOCK, blocks)
    lower, upper = (2, first) if lba == 1 else (last + 1, total - 1)
    require(lower <= table < upper and reserved_blocks <= upper - table,
            'GPT table overlaps header, usable range or LU boundary')
    require(guid != bytes(16), 'missing GPT disk GUID')
    return dict(first=first, last=last, guid=guid, table=table, count=count, blocks=blocks,
                crc=table_crc, raw=data[:length], table_bytes=table_bytes)


def snapshot(read, total):
    h = header(read_exact(read, 1, 1, total), 1, total)
    b = header(read_exact(read, total - 1, 1, total), total - 1, total)
    require(all(h[k] == b[k] for k in ('first', 'last', 'guid', 'count', 'blocks', 'crc')),
            'primary and backup GPT disagree')
    table = read_exact(read, h['table'], h['blocks'], total)[:h['table_bytes']]
    backup = read_exact(read, b['table'], b['blocks'], total)[:b['table_bytes']]
    require(table == backup and zlib.crc32(table) == h['crc'], 'GPT entry CRC or copy mismatch')
    entries = []
    for i in range(h['count']):
        entry = table[i * 128:(i + 1) * 128]
        if entry[:16] == bytes(16):
            require(entry == bytes(128), 'nonzero unused GPT entry')
            continue
        start, end = struct.unpack_from('<QQ', entry, 32)
        name = entry[56:128].decode('utf-16-le').split('\0', 1)[0]
        require(h['first'] <= start <= end <= h['last'], 'partition outside GPT usable range')
        require(entry[16:32] != bytes(16), 'missing partition GUID')
        entries.append(dict(name=name, start=start, end=end + 1,
                            guid=uuid.UUID(bytes_le=entry[16:32]).bytes,
                            type_guid=uuid.UUID(bytes_le=entry[:16]).bytes))
    ordered = sorted(entries, key=lambda e: e['start'])
    require(all(a['end'] <= b['start'] for a, b in zip(ordered, ordered[1:])), 'overlapping partitions')
    require(len({e['guid'] for e in ordered}) == len(ordered), 'duplicate partition GUIDs')
    users = [entry for entry in entries if entry['name'] == 'userdata']
    require(len(users) == 1, 'missing or duplicate userdata')
    digest = hashlib.sha256()
    for raw in (h['raw'], table, b['raw'], backup):
        digest.update(struct.pack('<I', len(raw)))
        digest.update(raw)
    return uuid.UUID(bytes_le=h['guid']).bytes, users[0], digest.digest()
