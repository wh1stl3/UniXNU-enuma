# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read the unique APFS Data-role UUID from the exact measured DBR on macOS."""
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile
import uuid

from .gpt import require


def data_uuid(listing, store):
    containers = [c for c in listing['Containers']
                  if [s['DeviceIdentifier'] for s in c['PhysicalStores']] == [store]]
    require(len(containers) == 1, 'seed APFS container is absent or ambiguous')
    volumes = [v for v in containers[0]['Volumes'] if 'Data' in v.get('Roles', ())]
    require(len(volumes) == 1, 'seed APFS Data role is absent or ambiguous')
    return uuid.UUID(volumes[0]['APFSVolumeUUID']).bytes


def inspect_data_uuid(blob, packed_format):
    require(sys.platform == 'darwin', 'APFS seed inspection requires macOS')
    size, extents = packed_format.regions(blob)
    require(size <= 1 << 31, 'unsupported maintenance seed size')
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
            return data_uuid(listing, backing.removeprefix('/dev/'))
        finally:
            subprocess.run([hdi, 'detach', backing], check=True, capture_output=True)
