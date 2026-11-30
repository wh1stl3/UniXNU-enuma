"""Host model of maintenance receipts and comparison against a current LU snapshot."""
from dataclasses import dataclass
from enum import Enum, auto
from hashlib import sha256, sha384
import re

from .gpt import BLOCK, lu_blocks, read_exact, require, snapshot as gpt_snapshot
from .offline_seed import inspect_data_uuid
from .placement import Observation, decode, observed_body, root_layout, sign_checked, verify


class Source(Enum):
    MAINTENANCE = auto()
    NORMAL = auto()


class Result(Enum):
    MISSING = auto()
    STALE = auto()
    MISMATCH = auto()
    MATCH_NO_GRANT = auto()


class MissingRead(ValueError):
    pass


class StaleRead(ValueError):
    pass


@dataclass(frozen=True)
class CapturedRead:
    generation: object
    lba: int
    count: int
    data: bytes

    def __post_init__(self):
        if (self.generation is None or type(self.lba) is not int or self.lba < 0 or type(self.count) is not int or
                not 1 <= self.count <= 4 or not isinstance(self.data, bytes) or
                len(self.data) != self.count * BLOCK):
            raise ValueError("invalid captured read")


@dataclass(frozen=True)
class Snapshot:
    source: Source
    # Opaque per-host-generation identity; distinct from policyEpoch.
    generation: object
    observation: Observation | None
    reads: tuple[CapturedRead, ...]

    def read_cached(self, lba, count):
        matches = tuple(r for r in self.reads if r.lba == lba and r.count == count)
        if not matches:
            raise MissingRead(f"current capture missing LBA {lba} count {count}")
        if len(matches) != 1:
            raise ValueError("ambiguous captured read")
        if matches[0].generation is not self.generation:
            raise StaleRead("cached read belongs to another generation")
        return matches[0].data


def maintenance_body(snapshot, generation, crypto, anchor, install, epoch, overlay, *,
                     lines, packed_seed, packed_format, data_volume_uuid=inspect_data_uuid):
    if (snapshot.source != Source.MAINTENANCE or generation is None or snapshot.generation is not generation):
        raise ValueError("not a current maintenance capture")
    if snapshot.observation is None:
        raise MissingRead("maintenance observation incomplete")
    body = observed_body(snapshot.read_cached, snapshot.observation, crypto, anchor, install, epoch, overlay)
    media = _validate_terminal(lines, snapshot, crypto, anchor, packed_seed, packed_format, data_volume_uuid)
    require(media == decode(body)['mediaIDHash'], 'terminal media digest mismatch')
    return body


def sign_maintenance(snapshot, generation, crypto, anchor, install, epoch, overlay, *,
                     lines, packed_seed, packed_format, private, public, sign_owner_bytes,
                     data_volume_uuid=inspect_data_uuid):
    body = maintenance_body(snapshot, generation, crypto, anchor, install, epoch, overlay,
                            lines=lines, packed_seed=packed_seed, packed_format=packed_format,
                            data_volume_uuid=data_volume_uuid)
    return sign_checked(body, install, epoch, anchor, snapshot.read_cached, snapshot.observation,
                        crypto, private, public, sign_owner_bytes)


def compare_normal(snapshot, generation, envelope, pin, anchor, crypto):
    # No reader is passed in: the verifier can only see immutable copied bytes.
    if snapshot.source != Source.NORMAL or generation is None or snapshot.generation is not generation:
        return Result.STALE
    if snapshot.observation is None:
        return Result.MISSING
    try:
        verify(envelope, pin, anchor, snapshot.read_cached, snapshot.observation, crypto)
    except MissingRead:
        return Result.MISSING
    except StaleRead:
        return Result.STALE
    except ValueError:
        return Result.MISMATCH
    return Result.MATCH_NO_GRANT


def record_maintenance_gpt(reported_gpt, *, historical_digest=None):
    """Record a transcribed GPT field; historical equality is not a validation gate."""
    require(re.fullmatch(r'[0-9a-f]{64}', reported_gpt) is not None, 'terminal GPT digest format')
    reported = bytes.fromhex(reported_gpt)
    return reported, None if historical_digest is None else reported == historical_digest


def _validate_terminal(lines, capture, crypto, anchor, packed_seed, packed_format, data_volume_uuid):
    """Match one local terminal transcript to independent, immutable signer inputs."""
    prefix = 'ENUSTOR1_MAINT '
    rows = [line[len(prefix):] for line in lines if line.startswith(prefix)]
    require(len(rows) == 9 and rows[-1] ==
            'terminal acquisition-complete; offline validation required; no grant',
            'missing, failed or mixed terminal acquisition')
    obs = capture.observation
    match = re.fullmatch(r'geometry lun=0 last=(\d{1,10}) block=4096 seed_bytes=(\d{1,10}) seed_logical=(\d{1,10})',
                         rows[0])
    require(match is not None, 'terminal geometry format')
    require(tuple(map(int, match.groups())) == (obs.last_lba, len(packed_seed), obs.seed_bytes) and
            obs.lun == 0 and obs.seed_kind == 1 and 4096 <= obs.seed_bytes <= 1 << 31 and
            obs.seed_bytes % BLOCK == 0, 'terminal geometry mismatch')
    digests = {}
    for row, name, size in zip(rows[1:-1], ('media', 'gpt', 'root', 'os', 'systemos', 'packed', 'seed'),
                               (32, 32, 32, 48, 48, 32, 32)):
        require(re.fullmatch(name + r'=[0-9a-f]{' + str(size * 2) + '}', row) is not None,
                'terminal digest format')
        digests[name] = bytes.fromhex(row.split('=', 1)[1])


    total = lu_blocks(obs.last_lba, obs.logical_block_bytes)
    _, user, gpt_digest = gpt_snapshot(capture.read_cached, total)
    raw = read_exact(capture.read_cached, user['start'], 1, total)
    _, windows = root_layout(raw, user['end'] - user['start'])
    require(digests['gpt'] == gpt_digest and digests['root'] == sha256(raw).digest(),
            'terminal GPT/SHNGROOT mismatch')
    require(digests['packed'] == sha256(packed_seed).digest() and
            digests['seed'] == obs.seed_sha256, 'terminal seed mismatch')
    logical, extents = packed_format.regions(packed_seed)
    require(logical == obs.seed_bytes and bytes.fromhex(packed_format.logical_hash(logical, extents)) ==
            obs.seed_sha256, 'local packed seed logical identity')
    roles = (('os', b'OS', obs.os_policy), ('systemos', b'SystemOS', obs.systemos_policy))
    uuids = set()
    for name, role, policy in roles:
        size, uuid, image_digest = crypto.root_identity(policy, anchor)
        require((size, image_digest) == windows[role] and any(uuid) and uuid not in uuids and
                digests[name] == sha384(policy).digest(), 'terminal root policy mismatch')
        uuids.add(uuid)
    require(isinstance(obs.data_uuid, bytes) and len(obs.data_uuid) == 16 and any(obs.data_uuid) and
            data_volume_uuid(packed_seed, packed_format) == obs.data_uuid, 'local APFS Data volume identity')
    return digests['media']
