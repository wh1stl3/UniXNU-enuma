# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read the selected APFS Data UUID from the exact measured DBR on macOS."""
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile
import uuid

from .gpt import require


# Frozen enuma r3 inputs from docs/seed-systemgroup-r3-20261127.md.
_R3_PACKED = '2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2'
_R3_LOGICAL = 'ccfc5443632457621f99c5149c33ebdbf74a5aaf9645d70c494cba21eeb76b45'
_R3_BYTES = 2146996224
_R3_UUID = uuid.UUID('62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F')


@dataclass(frozen=True)
class SeedVolume:
    physical_store: str
    volume_uuid: uuid.UUID
    roles: tuple[str, ...]
    selection: str


def _select_volume(listing, store, *, pinned_r3=False):
    containers = [c for c in listing['Containers']
                  if [s['DeviceIdentifier'] for s in c['PhysicalStores']] == [store]]
    require(len(containers) == 1, 'seed APFS container is absent or ambiguous')
    volumes = containers[0]['Volumes']
    if pinned_r3:
        found = []
        for volume in volumes:
            identity = uuid.UUID(volume['APFSVolumeUUID'])
            roles = volume.get('Roles')
            require(isinstance(roles, list), 'pinned r3 APFS Roles must be a list')
            require('Data' not in roles, 'pinned r3 conflicts with an explicit APFS Data role')
            if identity == _R3_UUID:
                found.append(roles)
        require(len(found) == 1, 'pinned r3 APFS volume UUID is absent or ambiguous')
        require(found[0] == [], 'pinned r3 APFS Roles must be empty')
        return SeedVolume(store, _R3_UUID, (), 'pinned-r3-roleless-uuid')
    data = [v for v in volumes if isinstance(v.get('Roles'), list) and 'Data' in v['Roles']]
    require(len(data) == 1, 'seed APFS Data role is absent or ambiguous')
    return SeedVolume(store, uuid.UUID(data[0]['APFSVolumeUUID']), tuple(data[0]['Roles']), 'explicit-data-role')


def data_uuid(listing, store):
    return _select_volume(listing, store).volume_uuid.bytes


def inspect_seed_volume(blob, packed_format):
    require(sys.platform == 'darwin', 'APFS seed inspection requires macOS')
    size, extents = packed_format.regions(blob)
    require(size <= 1 << 31, 'unsupported maintenance seed size')
    pinned_r3 = sha256(blob).hexdigest() == _R3_PACKED
    if pinned_r3:
        require(size == _R3_BYTES and packed_format.logical_hash(size, extents) == _R3_LOGICAL,
                'pinned r3 logical identity mismatch')
    with tempfile.TemporaryDirectory(prefix='enuma-apfs-evidence-') as directory:
        raw = Path(directory) / 'seed.raw'
        with raw.open('xb') as stream:
            stream.truncate(size)
            for offset, data in extents:
                stream.seek(offset)
                stream.write(data)
        hdi = '/usr/bin/hdiutil'
        response = plistlib.loads(subprocess.check_output(
            [hdi, 'attach', '-readonly', '-nomount', '-nobrowse',
             '-imagekey', 'diskimage-class=CRawDiskImage', '-plist', raw]))
        # hdiutil lists the raw backing device before synthesized APFS devices.
        backing = response['system-entities'][0]['dev-entry']
        require(re.fullmatch(r'/dev/disk[0-9]+', backing), 'unexpected APFS backing device')
        try:
            listing = plistlib.loads(subprocess.check_output(['/usr/sbin/diskutil', 'apfs', 'list', '-plist']))
            return _select_volume(listing, backing.removeprefix('/dev/'), pinned_r3=pinned_r3)
        finally:
            subprocess.run([hdi, 'detach', backing], check=True, capture_output=True)


def inspect_data_uuid(blob, packed_format):
    return inspect_seed_volume(blob, packed_format).volume_uuid.bytes
