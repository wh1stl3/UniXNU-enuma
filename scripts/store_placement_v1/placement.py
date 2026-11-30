"""ENUSTOR1 host-only codec and read-only placement check; no capability issuer."""
import ctypes
from dataclasses import dataclass
from hashlib import sha256, sha384
import struct
import tempfile
from pathlib import Path

from .gpt import BLOCK, MAX_U64, lu_blocks, read10_extent, read_exact, require, snapshot

MAGIC = b'ENUSTOR1'
BODY, SIGNATURE = 456, 384
LAYOUT = (
    ('magic', 0, '8s'), ('version', 8, 'I'), ('bodyBytes', 12, 'I'),
    ('anchorSHA256', 16, '32s'), ('installUUID', 48, '16s'), ('policyEpoch', 64, 'Q'),
    ('overlayUUID', 72, '16s'), ('mediaIDHash', 88, '32s'), ('lun', 120, 'I'),
    ('logicalBlockBytes', 124, 'I'), ('lunBlockCount', 128, 'Q'), ('diskGUID', 136, '16s'),
    ('partitionTypeGUID', 152, '16s'), ('partitionGUID', 168, '16s'),
    ('partFirst', 184, 'Q'), ('partEnd', 192, 'Q'), ('gptSnapshotSHA256', 200, '32s'),
    ('rootManifestSHA256', 232, '32s'), ('imageBytes', 264, 'Q'), ('osPolicySHA384', 272, '48s'),
    ('systemOsPolicySHA384', 320, '48s'), ('overlayFormat', 368, 'I'),
    ('storeFirst', 372, 'Q'), ('storeEnd', 380, 'Q'), ('reserveBlocks', 388, 'Q'),
    ('seedHashKind', 396, 'I'), ('seedSHA256', 400, '32s'), ('seedLogicalBytes', 432, 'Q'),
    ('dataVolumeUUID', 440, '16s'),
)
FORMATS = {name: (offset, struct.Struct('<' + fmt)) for name, offset, fmt in LAYOUT}
UUIDS = ('installUUID', 'overlayUUID', 'diskGUID', 'partitionTypeGUID', 'partitionGUID', 'dataVolumeUUID')
OVERLAY_FIELDS = (
    'installUUID', 'overlayUUID', 'mediaIDHash', 'lun', 'logicalBlockBytes', 'lunBlockCount',
    'diskGUID', 'partitionTypeGUID', 'partitionGUID', 'partFirst', 'partEnd',
    'overlayFormat', 'storeFirst', 'storeEnd', 'reserveBlocks', 'seedHashKind', 'seedSHA256',
    'seedLogicalBytes', 'dataVolumeUUID',
)


def decode(body):
    require(isinstance(body, bytes) and len(body) == BODY, 'placement body length')
    f = {name: field.unpack_from(body, offset)[0] for name, (offset, field) in FORMATS.items()}
    require((f['magic'], f['version'], f['bodyBytes']) == (MAGIC, 1, BODY), 'placement format')
    require(f['policyEpoch'] and all(any(f[name]) for name in UUIDS), 'zero epoch or UUID')
    require(f['lun'] == 0 and f['logicalBlockBytes'] == BLOCK and f['overlayFormat'] == 2 and
            f['seedHashKind'] in (1, 2), 'unsupported placement features')
    return f


def encode(fields):
    require(fields.keys() == FORMATS.keys(), 'placement field set')
    body = bytearray(BODY)
    for name, (offset, field) in FORMATS.items():
        value = fields[name]
        if field.format.endswith('s'):
            require(isinstance(value, bytes) and len(value) == field.size, f'{name} byte length')
        else:
            require(type(value) is int and 0 <= value < 1 << (8 * field.size), f'{name} width')
        field.pack_into(body, offset, value)
    body = bytes(body)
    decode(body)
    return body


def overlay_digest(body):
    decode(body)
    pieces = (body[offset:offset + field.size] for offset, field in
              (FORMATS[name] for name in OVERLAY_FIELDS))
    return sha256(b'ENUOVLY1' + b''.join(pieces)).digest()


@dataclass(frozen=True)
class Observation:
    """Host fixture facts: frozen, same LU snapshot; no runtime evidence producer."""
    manufacturer_id_bytes: bytes
    serial_descriptor: bytes
    lun: int
    logical_block_bytes: int
    last_lba: int
    reserve_blocks: int
    os_policy: bytes
    systemos_policy: bytes
    seed_kind: int
    seed_sha256: bytes
    seed_bytes: int
    data_uuid: bytes


@dataclass(frozen=True)
class Pin:
    install_uuid: bytes
    epoch: int
    envelope_sha256: bytes


class RootView(ctypes.Structure):
    # Copied from scripts/verify-enuma-owner-policy.py:15–18; hashes is not consumed here.
    _fields_ = [('hashes', ctypes.c_void_p), ('image_bytes', ctypes.c_uint64),
                ('block_count', ctypes.c_uint64), ('generation', ctypes.c_uint64),
                ('volume_uuid', ctypes.c_uint8 * 16), ('image_sha256', ctypes.c_uint8 * 32)]


class HostCrypto:
    def __init__(self, library):
        lib = ctypes.CDLL(str(library))
        buf = ctypes.c_char_p
        self.signature = lib.enu_host_signature
        self.signature.argtypes = [buf, buf, ctypes.c_size_t, buf]
        self.signature.restype = ctypes.c_int
        self.root_open = lib.vr_host_open
        self.root_open.argtypes = [buf, ctypes.c_size_t, buf, ctypes.c_uint64, ctypes.POINTER(RootView)]
        self.root_open.restype = ctypes.c_int

    def root_identity(self, policy, anchor):
        view = RootView()
        require(isinstance(policy, bytes) and self.root_open(policy, len(policy), anchor, 1,
                                                            ctypes.byref(view)) == 0,
                'root policy envelope')
        return view.image_bytes, bytes(view.volume_uuid), bytes(view.image_sha256)


def anchor_digest(anchor):
    # Same anchor shape as VerifiedRoot/src/verified_root.c:30-32.
    require(isinstance(anchor, bytes) and len(anchor) == 395 and anchor[:8] == b'VROOTKEY' and
            anchor[8] & 128 and anchor[391] & 1 and anchor[392:] == b'\x01\x00\x01', 'owner anchor')
    return sha256(anchor).digest()


def media_digest(manufacturer_id_bytes, serial_descriptor):
    # RootMediaIdentity.h accepts the UFS response; this boundary checks its byte shape.
    require(isinstance(manufacturer_id_bytes, bytes) and len(manufacturer_id_bytes) == 2 and
            isinstance(serial_descriptor, bytes) and 4 <= len(serial_descriptor) <= 254 and
            len(serial_descriptor) % 2 == 0 and serial_descriptor[0] == len(serial_descriptor) and
            serial_descriptor[1] == 5, 'media descriptor encoding')
    return sha256(b'ENUUFS01' + manufacturer_id_bytes + serial_descriptor).digest()


def root_layout(raw, partition_blocks):
    # SHNGROOT field/extent checks adapted from ShengUfs RootLayout.h; BSD-2-Clause-Patent
    # notice on source header; see host record for the pinned source and license.
    magic, version, count, image_bytes = struct.unpack_from('<8sIIQ', raw)
    require(magic == b'SHNGROOT' and ((version == 1 and 0 < count <= 4) or
                                    (version == 2 and 0 < count <= 8)), 'root manifest format')
    require(sha256(raw[:4064]).digest() == raw[4064:], 'root manifest digest')
    require(image_bytes >= BLOCK and image_bytes % BLOCK == 0 and
            image_bytes // BLOCK <= partition_blocks, 'root image size')
    windows, ranges, names = {}, [], set()
    for i in range(count):
        label, offset, size, block, flags, digest = struct.unpack_from('<32sQQII32s', raw, 24 + i * 128)
        name, separator, _ = label.partition(b'\0')
        require(separator and name and all(32 <= b <= 126 for b in name) and name not in names,
                'root manifest name')
        names.add(name)
        require(BLOCK <= offset < image_bytes and offset % BLOCK == 0 and
                0 < size <= image_bytes - offset, 'root extent')
        rounded = ((size - 1) // BLOCK + 1) * BLOCK
        require(rounded <= image_bytes - offset, 'root rounded extent')
        require(all(offset >= end or rounded <= start - offset for start, end in ranges),
                'root overlap')
        ranges.append((offset, offset + rounded))
        if (block, flags) == (512, 1):
            require(size % 512 == 0, 'root window size')
            windows[name] = (size, digest)
        else:
            require(version == 2 and (block, flags) == (4096, 3), 'root entry type')
    require(windows.keys() == {b'OS', b'SystemOS'} and count - len(windows) <= 4, 'root roles')
    return image_bytes, windows


def store_window(part_first, part_end, total, image_bytes, reserve, seed_bytes):
    require(all(type(n) is int for n in (part_first, part_end, total, image_bytes, reserve, seed_bytes)) and
            0 <= part_first < part_end <= total <= 1 << 32 and
            BLOCK <= image_bytes <= MAX_U64 and image_bytes % BLOCK == 0 and
            BLOCK <= seed_bytes <= MAX_U64 and seed_bytes % BLOCK == 0 and
            0 <= reserve <= 16384 * 256, 'store geometry/size')
    partition = part_end - part_first
    image_blocks = image_bytes // BLOCK
    require(image_blocks <= partition and 1024 <= partition - image_blocks, 'root guard')
    pages = seed_bytes // BLOCK
    bitmap = (pages - 1) // 32768 + 1
    require(reserve < partition and 1 + bitmap <= partition - reserve and
            pages <= partition - reserve - 1 - bitmap, 'store capacity')
    end = part_end - reserve
    first = end - pages - bitmap - 1
    require(first - part_first >= image_blocks + 1024, 'store overlaps root guard')
    # The whole overlay is not a single CDB; only per-command counts are 16 bit.
    read10_extent(first, 1, total)
    read10_extent(end - 1, 1, total)
    return first, end


def observed_body(read, obs, crypto, anchor, install_uuid, epoch, overlay_uuid):
    require(obs.lun == 0, 'unsupported medium LU')
    media_id = media_digest(obs.manufacturer_id_bytes, obs.serial_descriptor)
    require(isinstance(obs.seed_sha256, bytes) and len(obs.seed_sha256) == 32 and
            type(obs.seed_bytes) is int and BLOCK <= obs.seed_bytes <= MAX_U64 and
            obs.seed_bytes % BLOCK == 0 and obs.seed_kind == (1 if obs.seed_bytes <= 1 << 31 else 2),
            'seed identity or size')
    key_hash = anchor_digest(anchor)
    total = lu_blocks(obs.last_lba, obs.logical_block_bytes)
    disk, user, gpt_digest = snapshot(read, total)
    raw = read_exact(read, user['start'], 1, total)
    image_bytes, windows = root_layout(raw, user['end'] - user['start'])
    policies = []
    root_uuids = set()
    for role, envelope in ((b'OS', obs.os_policy), (b'SystemOS', obs.systemos_policy)):
        size, uuid, digest = crypto.root_identity(envelope, anchor)
        require((size, digest) == windows[role] and any(uuid) and uuid not in root_uuids,
                'root policy/manifest mismatch')
        root_uuids.add(uuid)
        policies.append(sha384(envelope).digest())
    first, end = store_window(user['start'], user['end'], total, image_bytes, obs.reserve_blocks, obs.seed_bytes)
    return encode(dict(
        magic=MAGIC, version=1, bodyBytes=BODY, anchorSHA256=key_hash,
        installUUID=install_uuid, policyEpoch=epoch, overlayUUID=overlay_uuid,
        mediaIDHash=media_id,
        lun=obs.lun, logicalBlockBytes=obs.logical_block_bytes, lunBlockCount=total, diskGUID=disk,
        partitionTypeGUID=user['type_guid'], partitionGUID=user['guid'], partFirst=user['start'],
        partEnd=user['end'], gptSnapshotSHA256=gpt_digest, rootManifestSHA256=sha256(raw).digest(),
        imageBytes=image_bytes, osPolicySHA384=policies[0], systemOsPolicySHA384=policies[1],
        overlayFormat=2, storeFirst=first, storeEnd=end, reserveBlocks=obs.reserve_blocks,
        seedHashKind=obs.seed_kind, seedSHA256=obs.seed_sha256, seedLogicalBytes=obs.seed_bytes,
        dataVolumeUUID=obs.data_uuid))


def verify(envelope, pin, anchor, read, obs, crypto):
    """Raise on failure; success is a host check, not a writable handle."""
    require(isinstance(envelope, bytes) and len(envelope) == BODY + SIGNATURE, 'placement envelope length')
    body, signature = envelope[:BODY], envelope[BODY:]
    fields = decode(body)
    require(anchor_digest(anchor) == fields['anchorSHA256'], 'placement anchor mismatch')
    require(crypto.signature(anchor, body, BODY, signature) == 1, 'placement signature')
    require(fields['installUUID'] == pin.install_uuid and fields['policyEpoch'] == pin.epoch and
            sha256(envelope).digest() == pin.envelope_sha256, 'placement pin (install/epoch/envelope)')
    require(fields['mediaIDHash'] == media_digest(obs.manufacturer_id_bytes, obs.serial_descriptor),
            'placement observation mismatch: media identity')
    require(body == observed_body(read, obs, crypto, anchor, pin.install_uuid, pin.epoch, fields['overlayUUID']),
            'placement observation mismatch')


def sign_checked(body, install_uuid, epoch, anchor, read, obs, crypto, private, public, sign_owner_bytes):
    """Return a checked fixture envelope; never publish or sign on failed observations."""
    fields = decode(body)
    require(body == observed_body(read, obs, crypto, anchor, install_uuid, epoch, fields['overlayUUID']),
            'placement observation mismatch')
    with tempfile.TemporaryDirectory() as tmp:
        source, output = Path(tmp) / 'body.bin', Path(tmp) / 'signature.bin'
        source.write_bytes(body)
        signature = sign_owner_bytes(source, private, public, output)
    require(len(signature) == SIGNATURE and crypto.signature(anchor, body, BODY, signature) == 1,
            'placement signer/anchor mismatch')
    return body + signature
