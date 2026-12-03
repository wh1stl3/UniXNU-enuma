# SPDX-License-Identifier: BSD-2-Clause-Patent
# GPT fixture adaptation: Copyright (c) 2026, UniXNU contributors.
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import uuid
import zlib
from dataclasses import replace
from unittest.mock import Mock, patch

SCRIPTS = Path(__file__).resolve().parents[1]
BASE = SCRIPTS.parents[2] / 'UniXNU'
PIN = '693f5d9cae8a408dd18b39f3f9fdc4228c934241'
VR_PIN = '974f043d0c71ba2e60331483a41c6c6d35274ee3'
VR = BASE / 'kits/VerifiedRoot'
sys.path.insert(0, str(SCRIPTS))
from store_placement_v1 import gpt, placement as p
from store_placement_v1 import evidence as e
from store_placement_v1 import offline_seed
from store_placement_v1 import gpt_bundle as gb
from prepare_enuma_root_image import header as root_header


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


BLOCK = gpt.BLOCK
TOTAL = 65536
USER = 256
INSTALL = uuid.UUID(int=10).bytes
OVERLAY = uuid.UUID(int=11).bytes
TYPE = uuid.UUID('0fc63daf-8483-4772-8e79-3d69d8477de4')
HISTORICAL_GPT_FILES = (
    'gpt-primary-lba0-1.bin', 'gpt-primary-entries-lba2-3.bin',
    'gpt-backup-head-lba61880319.bin', 'gpt-backup-entries-lba61880315-16.bin',
)


def missing_historical_gpt_files(directory):
    return tuple(name for name in HISTORICAL_GPT_FILES if not (directory / name).is_file())


def h(data):
    return hashlib.sha256(data).digest()


def crc_header(block):
    length = struct.unpack_from('<I', block, 12)[0]
    struct.pack_into('<I', block, 16, 0)
    struct.pack_into('<I', block, 16, zlib.crc32(block[:length]))


def fixture(root, count=128, total=TOTAL):
    # Copied/adapted from UniXNU@693f5d9c scripts/dual_sys/test_dual_sys.py:26-46.
    # Sparse synthetic LU instead of GPT rewrite regions; fixed GUIDs instead of uuid4().
    blocks = max(16384, count * 128) // BLOCK
    table = bytearray(blocks * BLOCK)
    for i, name, start, end in ((0, 'metadata', 2 + blocks, USER - 1),
                               (1, 'userdata', USER, total - blocks - 2)):
        offset = i * 128
        table[offset:offset + 16] = TYPE.bytes_le
        table[offset + 16:offset + 32] = uuid.UUID(int=i + 1).bytes_le
        struct.pack_into('<QQQ', table, offset + 32, start, end, 0x1000000000000000)
        label = name.encode('utf-16-le')
        table[offset + 56:offset + 56 + len(label)] = label
    guid = uuid.UUID('00112233-4455-6677-8899-aabbccddeeff').bytes_le

    def hdr(lba, other, entries):
        result = bytearray(BLOCK)
        struct.pack_into('<8sIIIIQQQQ16sQIII', result, 0, b'EFI PART', 0x10000, 92, 0, 0,
                         lba, other, 2 + blocks, total - blocks - 2, guid, entries, count, 128,
                         zlib.crc32(table[:count * 128]))
        crc_header(result)
        return result

    backup = total - 1 - blocks
    disk = {1: hdr(1, total - 1, 2), total - 1: hdr(total - 1, 1, backup), USER: root}
    for i in range(blocks):
        region = table[i * BLOCK:(i + 1) * BLOCK]
        disk[2 + i] = disk[backup + i] = region
    return disk


class FaultLU:
    def __init__(self, disk, fault=None, short=False):
        self.blocks = {lba: bytes(data) for lba, data in disk.items()}
        self.calls = []
        self.fault = fault
        self.short = short

    def read(self, lba, count):
        self.calls.append((lba, count))
        if lba == self.fault:
            if self.short:
                return b''
            raise OSError('injected read failure')
        return b''.join(self.blocks[i] for i in range(lba, lba + count))

    def write(self, *_args):
        raise AssertionError('host test must never write the LU')


class StoreV1Tests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for directory, revision in ((BASE, PIN), (VR, VR_PIN)):
            if subprocess.check_output(['git', '-C', directory, 'rev-parse', 'HEAD'], text=True).strip() != revision:
                raise ValueError(f'{directory} source pin mismatch')
        for name in ('include/verified_root.h', 'src/verified_root.c', 'tests/openssl_provider.c',
                     'tools/manifest.py', 'adapters/xnu_crypto.c'):
            fixed = subprocess.check_output(['git', '-C', VR, 'show', 'HEAD:' + name])
            if (VR / name).read_bytes().replace(b'\r\n', b'\n') != fixed:
                raise ValueError(f'{name} differs from the pinned VerifiedRoot source')
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.tmp = Path(tmp.name)
        library = cls.tmp / 'verified.so'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fPIC', '-shared',
                        '-I', VR / 'include', '-I', VR / 'tests', SCRIPTS / 'store_placement_v1/vr_host.c',
                        VR / 'src/verified_root.c', '-lcrypto', '-o', library], check=True)
        cls.crypto = p.HostCrypto(library)
        cls.owner_tool = load(SCRIPTS / 'enuma-owner-policy.py')
        cls.sign = staticmethod(cls.owner_tool.sign_owner_bytes)
        manifest = load(VR / 'tools/manifest.py')
        cls.private, cls.public = cls.tmp / 'private.pem', cls.tmp / 'public.pem'
        subprocess.run(['openssl', 'genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:3072',
                        '-out', cls.private], check=True, capture_output=True)
        subprocess.run(['openssl', 'pkey', '-in', cls.private, '-pubout', '-out', cls.public], check=True)
        cls.anchor = manifest.public_anchor(cls.public)
        entries, policies = [], []
        for i, name in enumerate(('OS', 'SystemOS'), 1):
            window = bytes([i]) * BLOCK
            directory = cls.tmp / name
            manifest.make(io.BytesIO(window), BLOCK, cls.private, cls.public, uuid.UUID(int=100 + i), 1, directory)
            entries.append(dict(name=name, offset=i * BLOCK, bytes=BLOCK, sha256=h(window).hex()))
            policies.append((directory / 'manifest.bin').read_bytes())
        cls.root = root_header(entries, 3 * BLOCK)
        cls.obs = p.Observation(bytes.fromhex('0123'), bytes.fromhex('0a054f60000000580020'),
                                0, BLOCK, TOTAL - 1, 512,
                                *policies, 1, h(b'\0' * BLOCK), BLOCK, uuid.UUID(int=12).bytes)
        cls.disk = fixture(cls.root)
        read = FaultLU(cls.disk).read
        cls.body = p.observed_body(read, cls.obs, cls.crypto, cls.anchor, INSTALL, 2, OVERLAY)
        cls.envelope = p.sign_checked(cls.body, INSTALL, 2, cls.anchor, read, cls.obs, cls.crypto,
                                      cls.private, cls.public, cls.sign)
        cls.pin = cls.pin_for(cls.envelope)

    @staticmethod
    def pin_for(envelope):
        fields = p.decode(envelope[:p.BODY])
        return p.Pin(fields['installUUID'], fields['policyEpoch'], h(envelope))

    def signed(self, body):
        """Independent negative-test signer; does not call the checked issuer."""
        src, sig = self.tmp / 'negative.in', self.tmp / 'negative.sig'
        src.write_bytes(body)
        subprocess.run(['openssl', 'dgst', '-sha256', '-sign', self.private,
                        '-out', sig, src], check=True)
        return body + sig.read_bytes()

    def verify(self, envelope=None, pin=None, backend=None, obs=None, anchor=None):
        p.verify(self.envelope if envelope is None else envelope,
                 self.pin if pin is None else pin, self.anchor if anchor is None else anchor,
                 (backend or FaultLU(self.disk)).read, obs or self.obs, self.crypto)

    def test_valid_read_only_and_exact_extents(self):
        lu = FaultLU(self.disk)
        self.assertIsNone(self.verify(backend=lu))
        self.assertEqual(lu.calls, [(1, 1), (65535, 1), (2, 4), (65531, 4), (256, 1)])
        fields = p.decode(self.body)
        self.assertEqual((fields['partFirst'], fields['partEnd']), (256, 65531))
        self.assertEqual((fields['storeFirst'], fields['storeEnd']), (65016, 65019))
        self.assertEqual(fields['partitionTypeGUID'], TYPE.bytes)
        self.assertEqual(lu.blocks, FaultLU(self.disk).blocks)

    @staticmethod
    def bundle_fixture(source, last, parts, root, os_policy, systemos_policy, packed, fmt, anchor, crypto, media):
        logical, extents = fmt.regions(packed)
        digest = h(b''.join(struct.pack('<I', len(raw)) + raw for _, raw in parts))
        receipt = dict(media=media, gpt=digest, root=h(root),
                       os=hashlib.sha384(os_policy).digest(), systemos=hashlib.sha384(systemos_policy).digest(),
                       packed=h(packed), seed=bytes.fromhex(fmt.logical_hash(logical, extents)))
        bundle = gb.Bundle(source, b'fixed-run-tag-v1', 0, last, BLOCK, media, len(packed), logical,
                           parts, receipt)
        inputs = dict(media_id=media, root_block=root, os_policy=os_policy, systemos_policy=systemos_policy,
                      packed_seed=packed, packed_format=fmt, anchor=anchor, crypto=crypto)
        return bundle, inputs

    def historical_gpt_bundle(self):
        repo = SCRIPTS.parent
        cache = repo / '.cache/android-ufs-identity-gpt-20261114-201917'
        owners = repo / 'out/owner-sign-20261113'
        required = [cache / name for name in HISTORICAL_GPT_FILES] + [
            repo / 'out/userdata-prepare-20261112-b/run-1/userdata/userdata-root.img',
            owners / 'os/manifest.bin', owners / 'systemos/manifest.bin', owners / 'os/anchor.bin',
            repo / 'out/data-seed-systemgroup-r3-20261127/data.systemgroup-r3.dbr',
        ]
        missing = [str(path.relative_to(repo)) for path in required if not path.is_file()]
        if missing:
            self.skipTest('historical GPT inputs unavailable; original bytes cannot be recovered from summaries; '
                          'restore original files at: ' + ', '.join(missing))
        ph = (cache / 'gpt-primary-lba0-1.bin').read_bytes()[BLOCK:]
        pe = (cache / 'gpt-primary-entries-lba2-3.bin').read_bytes()
        bh = (cache / 'gpt-backup-head-lba61880319.bin').read_bytes()
        be = (cache / 'gpt-backup-entries-lba61880315-16.bin').read_bytes()
        with (repo / 'out/userdata-prepare-20261112-b/run-1/userdata/userdata-root.img').open('rb') as stream:
            root = stream.read(BLOCK)
        packed = (repo / 'out/data-seed-systemgroup-r3-20261127/data.systemgroup-r3.dbr').read_bytes()
        return self.bundle_fixture(
            gb.Source.HISTORICAL_FIXTURE, 61880319, ((1, ph[:92]), (2, pe), (61880319, bh[:92]), (61880315, be)),
            root, (owners / 'os/manifest.bin').read_bytes(), (owners / 'systemos/manifest.bin').read_bytes(),
            packed, load(BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py'), (owners / 'os/anchor.bin').read_bytes(),
            self.crypto, h(b'fixture-only-media-id'))

    def test_gpt_bundle_historical_raw(self):
        bundle, inputs = self.historical_gpt_bundle()
        raw = gb.encode(bundle)
        self.assertEqual(len(raw), 17080)
        self.assertEqual(gb.decode(raw), bundle)
        verified = gb.verify(raw, **inputs)
        self.assertEqual(verified.source, gb.Source.HISTORICAL_FIXTURE)
        self.assertEqual(verified.userdata, (2686976, 61880315))
        self.assertEqual(verified.gpt_sha256.hex(),
                         '54eeb8023b9b90692c278d887ea7b45a41a3d31144202a1d224d2a8e99c7926e')

    def test_gpt_bundle_framing_and_evidence_reject(self):
        lu = FaultLU(self.disk)
        parts = ((1, lu.read(1, 1)[:92]), (2, lu.read(2, 4)), (TOTAL - 1, lu.read(TOTAL - 1, 1)[:92]),
                 (TOTAL - 5, lu.read(TOTAL - 5, 4)))
        bundle, inputs = self.bundle_fixture(
            gb.Source.MAINTENANCE_REPORTED, TOTAL - 1, parts, bytes(self.root), self.obs.os_policy,
            self.obs.systemos_policy, struct.pack('<8sIIQQ', b'DBRDISK1', 1, BLOCK, BLOCK, 0),
            load(BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py'), self.anchor, self.crypto,
            p.media_digest(self.obs.manufacturer_id_bytes, self.obs.serial_descriptor))
        raw = gb.encode(bundle)
        self.assertEqual(gb.verify(raw, **inputs).userdata, (USER, TOTAL - 5))

        def alter(offset, fmt, value):
            copy = bytearray(raw)
            struct.pack_into(fmt, copy, offset, value)
            return bytes(copy)

        def changed_receipt(key):
            return gb.encode(replace(bundle, receipt=bundle.receipt | {key: h(b'bad') if key not in
                                     ('os', 'systemos') else hashlib.sha384(b'bad').digest()}))

        def mirrored_table(offset, fmt, value):
            table = bytearray(parts[1][1])
            struct.pack_into(fmt, table, offset, value)
            headers = [bytearray(parts[index][1]) for index in (0, 2)]
            for head in headers:
                struct.pack_into('<I', head, 88, zlib.crc32(table))
                crc_header(head)
            changed = tuple((lba, bytes(data)) for (lba, _), data in
                            zip(parts, (headers[0], table, headers[1], table)))
            digest = h(b''.join(struct.pack('<I', len(data)) + data for _, data in changed))
            return gb.encode(replace(bundle, parts=changed, receipt=bundle.receipt | {'gpt': digest}))

        for bad, reason in (
            (raw[:511], 'size'), (raw[:-1], 'framing'), (raw + b'\0', 'framing'),
            (alter(124, '<I', 0xffffffff), 'segment extent'),
            (alter(136, '<I', 512), 'segment extent'),
            (alter(112 + 16, '<Q', 3), 'primary entries LBA'),
            (alter(508, '<I', 1), 'reserved'),
            (alter(36, '<I', 0), 'not complete/no-grant'),
            (alter(40, '<I', 0), 'not complete/no-grant'),
            (alter(24, '<I', 512), 'capacity/block size'),
            (alter(28, '<Q', 0xffffffff), 'capacity/block size'),
            (alter(20, '<I', 1), 'bundle LU'),
            (alter(512 + 16, '<I', 0), 'header CRC mismatch'),
            (alter(512 + 92, '<I', 1), 'entry CRC or copy mismatch'),
            (gb.encode(replace(bundle, parts=parts[2:] + parts[:2])), 'primary header LBA'),
            (changed_receipt('gpt'), 'receipt digest mismatch'),
            (changed_receipt('root'), 'SHNGROOT digest mismatch'),
            (changed_receipt('os'), 'os envelope digest mismatch'),
            (changed_receipt('systemos'), 'systemos envelope digest mismatch'),
            (changed_receipt('packed'), 'packed seed mismatch'),
            (changed_receipt('seed'), 'logical seed mismatch'),
            (mirrored_table(128 + 40, '<Q', TOTAL - 1), 'partition outside GPT usable range'),
            (mirrored_table(56, '<72s', 'userdata'.encode('utf-16le')),
             'missing or duplicate userdata'),
        ):
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                gb.verify(bad, **inputs)
        with self.assertRaisesRegex(ValueError, 'independent media mismatch'):
            gb.verify(raw, **(inputs | dict(media_id=h(b'other'))))
        with self.assertRaisesRegex(ValueError, 'media receipt mismatch'):
            gb.verify(alter(176, '<B', raw[176] ^ 1), **inputs)

        def slot_check(packet, *, tag=bundle.run_tag, want_size=None, want_hash=None, slot=None):
            size = len(packet) if want_size is None else want_size
            digest = h(packet) if want_hash is None else want_hash
            data = packet.ljust(gb.SLOT_BYTES, b'\0') if slot is None else slot
            return gb.verify_slot(data, expected_run_tag=tag, expected_length=size,
                                  expected_sha256=digest, **inputs)

        self.assertEqual(slot_check(raw).userdata, (USER, TOTAL - 5))
        historic = gb.encode(replace(bundle, source=gb.Source.HISTORICAL_FIXTURE))
        self.assertEqual(gb.verify(historic, **inputs).source, gb.Source.HISTORICAL_FIXTURE)
        stale = gb.encode(replace(bundle, run_tag=b'older-run-tag-v1'))
        with self.assertRaisesRegex(ValueError, 'historical fixture'):
            slot_check(historic)
        with self.assertRaisesRegex(ValueError, 'run tag mismatch'):
            slot_check(stale)
        with self.assertRaisesRegex(ValueError, 'run tag mismatch'):
            slot_check(raw, tag=b'wrong-run-tag-v1')
        with self.assertRaisesRegex(ValueError, 'slot read size'):
            slot_check(raw, slot=raw.ljust(gb.SLOT_BYTES - 1, b'\0'))
        with self.assertRaisesRegex(ValueError, 'length mismatch'):
            slot_check(raw, want_size=len(raw) + 1)
        with self.assertRaisesRegex(ValueError, 'nonzero tail'):
            slot_check(raw, slot=raw.ljust(gb.SLOT_BYTES - 1, b'\0') + b'\1')
        with self.assertRaisesRegex(ValueError, 'package digest mismatch'):
            slot_check(alter(8192, '<B', raw[8192] ^ 1), want_hash=h(raw))
        for bad, reason in (
            (alter(124, '<I', 0xffffffff), 'segment extent'),
            (alter(136, '<I', 512), 'segment extent'),
            (gb.encode(replace(bundle, parts=parts[2:] + parts[:2])), 'primary header LBA'),
            (alter(512 + 16, '<I', 0), 'header CRC mismatch'),
            (changed_receipt('gpt'), 'receipt digest mismatch'),
        ):
            with self.subTest(slot=reason), self.assertRaisesRegex(ValueError, reason):
                slot_check(bad)

        fixture = SCRIPTS.parent / 'candidates/ufs-store-evidence-20261130/test-gpt-memory.cpp'
        exe = self.tmp / 'test-gpt-memory'
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-pie', '-no-pie', str(fixture), '-lcrypto', '-o', str(exe)], check=True)
        maximum_parts = list(parts)
        for index in (0, 2):
            lba, head = maximum_parts[index]
            head = bytearray(head.ljust(BLOCK, b'\0'))
            struct.pack_into('<I', head, 12, BLOCK)
            crc_header(head)
            maximum_parts[index] = (lba, bytes(head))
        max_digest = h(b''.join(struct.pack('<I', len(part)) + part for _, part in maximum_parts))
        maximum = gb.encode(replace(bundle, parts=tuple(maximum_parts),
                                    receipt=bundle.receipt | {'gpt': max_digest}))
        self.assertEqual(len(maximum), gb.MAX_BYTES)
        for wire in (raw, maximum):
            emitted = subprocess.check_output([exe], input=wire)
            self.assertEqual(emitted, wire + h(wire))
            self.assertEqual(slot_check(emitted[:-32], want_hash=emitted[-32:]).userdata, (USER, TOTAL - 5))

    def test_existing_owner_root_format_unchanged(self):
        image, output = self.tmp / 'root.bin', self.tmp / 'owner-regression'
        image.write_bytes(bytes([1]) * BLOCK)
        argv = ['enuma-owner-policy.py', '--image', str(image), '--offset', '0',
                '--size', str(BLOCK), '--expected-sha256', h(image.read_bytes()).hex(),
                '--uuid', str(uuid.UUID(int=101)), '--generation', '1', '--private-key', str(self.private),
                '--public-key', str(self.public), '--output', str(output)]
        with patch.object(self.owner_tool, 'BASE', BASE), patch.object(sys, 'argv', argv):
            self.owner_tool.main()
        self.assertEqual((output / 'manifest.bin').read_bytes(), self.obs.os_policy)
        self.assertEqual((output / 'anchor.bin').read_bytes(), self.anchor)

    def evidence_fixture(self, source, generation, observations, backup=True, disk=None):
        disk = self.disk if disk is None else disk
        ranges = [(1, 1), (2, 4), (USER, 1)]
        if backup:
            ranges += [(TOTAL - 1, 1), (TOTAL - 5, 4)]
        records = tuple(e.CapturedRead(generation, lba, count, b''.join(bytes(disk[i])
                           for i in range(lba, lba + count))) for lba, count in ranges)
        return e.Snapshot(source, generation, observations, records)

    def test_maintenance_requires_complete_current_receipt(self):
        generation = object()
        capture = self.evidence_fixture(e.Source.MAINTENANCE, generation, self.obs)
        build = lambda snap, host: e.maintenance_body(
            snap, host, self.crypto, self.anchor, INSTALL, 2, OVERLAY, **self.terminal_inputs())
        self.assertEqual(build(capture, generation), self.body)
        with self.assertRaisesRegex(ValueError, 'not a current maintenance capture'):
            build(capture, object())
        for bad in (replace(capture, observation=None),
                    self.evidence_fixture(e.Source.MAINTENANCE, generation, self.obs, backup=False)):
            with self.assertRaises(e.MissingRead):
                build(bad, generation)
        self.assertEqual(e.compare_normal(capture, generation, self.envelope, self.pin,
                                         self.anchor, self.crypto), e.Result.STALE)

    def terminal_inputs(self):
        packed_format = load(BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py')
        packed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, BLOCK, BLOCK, 0)
        f = p.decode(self.body)
        rows = [f'geometry lun=0 last={TOTAL - 1} block=4096 seed_bytes=32 seed_logical=4096']
        for key, digest in dict(media=f['mediaIDHash'], gpt=f['gptSnapshotSHA256'],
                                root=f['rootManifestSHA256'], os=f['osPolicySHA384'],
                                systemos=f['systemOsPolicySHA384'], packed=h(packed),
                                seed=f['seedSHA256']).items():
            rows.append(f'{key}={digest.hex()}')
        rows.append('terminal acquisition-complete; offline validation required; no grant')
        return dict(lines=['ENUSTOR1_MAINT ' + row for row in rows], packed_seed=packed,
                    packed_format=packed_format, data_volume_uuid=lambda *_: self.obs.data_uuid)

    def test_terminal_receipt_binds_offline_inputs(self):
        generation = object()
        snap = self.evidence_fixture(e.Source.MAINTENANCE, generation, self.obs)
        inputs = self.terminal_inputs()
        rows = inputs['lines']
        def check(lines=rows, volume=inputs['data_volume_uuid']):
            return e.maintenance_body(snap, generation, self.crypto, self.anchor, INSTALL, 2, OVERLAY,
                                      **(inputs | dict(lines=lines, data_volume_uuid=volume)))
        self.assertEqual(check(), self.body)
        with self.assertRaisesRegex(ValueError, 'volume identity'):
            check(volume=lambda *_: bytes(16))
        with self.assertRaisesRegex(ValueError, 'failed or mixed'):
            check(rows + rows)
        for i in range(1, 8):
            bad = list(rows)
            bad[i] = bad[i][:-1] + ('0' if bad[i][-1] != '0' else '1')
            with self.subTest(row=i), self.assertRaises(ValueError):
                check(bad)

    def test_historical_gpt_is_comparison_only(self):
        generation = object()
        snapshot = self.evidence_fixture(e.Source.MAINTENANCE, generation, self.obs)
        inputs = self.terminal_inputs()
        rows = inputs['lines']
        _, _, historical = gpt.snapshot(snapshot.read_cached, TOTAL)
        self.assertEqual(e.record_maintenance_gpt(historical.hex(), historical_digest=historical),
                         (historical, True))
        reported = h(b'different reported GPT')
        self.assertEqual(e.record_maintenance_gpt(reported.hex()), (reported, None))
        changed = list(rows)
        changed[2] = 'ENUSTOR1_MAINT gpt=' + reported.hex()
        self.assertEqual(e.record_maintenance_gpt(reported.hex(), historical_digest=historical),
                         (reported, False))
        with self.assertRaisesRegex(ValueError, 'terminal GPT digest format'):
            e.record_maintenance_gpt(reported.hex()[:-1], historical_digest=historical)
        signer = Mock()
        with self.assertRaisesRegex(ValueError, 'terminal GPT/SHNGROOT mismatch'):
            e.sign_maintenance(snapshot, generation, self.crypto, self.anchor, INSTALL, 2, OVERLAY,
                               private=self.private, public=self.public, sign_owner_bytes=signer,
                               **(inputs | dict(lines=changed)))
        signer.assert_not_called()

    def test_media_log_one_hex_change_never_reaches_signer(self):
        generation = object()
        snap = self.evidence_fixture(e.Source.MAINTENANCE, generation, self.obs)
        inputs = self.terminal_inputs()
        signer = Mock(wraps=self.sign)

        def issue(lines):
            return e.sign_maintenance(snap, generation, self.crypto, self.anchor, INSTALL, 2, OVERLAY,
                                      private=self.private, public=self.public, sign_owner_bytes=signer,
                                      **(inputs | dict(lines=lines)))

        rows = inputs['lines']
        bad = list(rows)
        bad[1] = bad[1][:-1] + ('0' if bad[1][-1] != '0' else '1')
        with self.assertRaisesRegex(ValueError, 'terminal media digest mismatch'):
            issue(bad)
        signer.assert_not_called()
        self.assertEqual(issue(rows), self.envelope)
        signer.assert_called_once()

    def test_offline_seed_requires_unique_data_role_from_exact_store(self):
        target = uuid.UUID(bytes=self.obs.data_uuid)
        data = dict(Roles=['Data'], APFSVolumeUUID=str(target))
        volumes = [dict(Roles=['System'], APFSVolumeUUID=str(uuid.UUID(int=99))), data]
        container = dict(APFSContainerUUID=str(uuid.UUID(int=98)),
                         PhysicalStores=[{'DeviceIdentifier': 'disk3'}], Volumes=volumes)
        listing = dict(Containers=[container])
        self.assertEqual(offline_seed.data_uuid(listing, 'disk3'), target.bytes)
        with self.assertRaisesRegex(ValueError, 'container'):
            offline_seed.data_uuid(listing, 'disk4')
        for bad in ([volumes[0]], [data, data]):
            with self.assertRaisesRegex(ValueError, 'Data role'):
                offline_seed.data_uuid(dict(Containers=[dict(container, Volumes=bad)]), 'disk3')

    def test_offline_roleless_exception_requires_exact_pins_and_volume(self):
        packed_format = load(BASE / 'drivers/DarwinBoot/Test/packed_ramdisk.py')
        packed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, BLOCK, BLOCK, 0)
        same_logical = (struct.pack('<8sIIQQ', b'DBRDISK1', 1, BLOCK, BLOCK, 1) +
                        struct.pack('<QQ', 0, BLOCK) + bytes(BLOCK))
        logical = h(bytes(BLOCK)).hex()
        self.assertEqual(packed_format.logical_hash(*packed_format.regions(same_logical)), logical)
        target = str(offline_seed._R3_UUID)
        roleless = dict(Name='Data', Roles=[], APFSVolumeUUID=target)
        foreign = dict(Name='Data', Roles=[], APFSVolumeUUID=str(uuid.UUID(int=99)))
        explicit = dict(foreign, Roles=['Data'])
        container = dict(PhysicalStores=[{'DeviceIdentifier': 'disk3'}], Volumes=[roleless])
        attach = {'system-entities': [{'dev-entry': '/dev/disk3'}]}

        def inspect(*, blob=packed, volumes=None, containers=None, logical_hex=logical, size=BLOCK):
            listing = dict(Containers=containers if containers is not None else [
                dict(container, Volumes=volumes if volumes is not None else [roleless])])
            with (patch.object(offline_seed.sys, 'platform', 'darwin'),
                  patch.multiple(offline_seed, _R3_PACKED=h(packed).hex(), _R3_LOGICAL=logical, _R3_BYTES=size),
                  patch.object(packed_format, 'logical_hash', return_value=logical_hex),
                  patch.object(offline_seed.plistlib, 'loads', side_effect=[attach, listing]),
                  patch.object(offline_seed.subprocess, 'check_output', return_value=b'plist') as cmd,
                  patch.object(offline_seed.subprocess, 'run') as detach):
                try:
                    return offline_seed.inspect_seed_volume(blob, packed_format)
                finally:
                    if cmd.called:
                        self.assertEqual(cmd.call_args_list[0].args[0][:5],
                                         ['/usr/bin/hdiutil', 'attach', '-readonly', '-nomount', '-nobrowse'])
                        detach.assert_called_once_with(['/usr/bin/hdiutil', 'detach', '/dev/disk3'],
                                                       check=True, capture_output=True)

        result = inspect()
        self.assertEqual((result.physical_store, result.volume_uuid.hex, result.roles, result.selection),
                         ('disk3', uuid.UUID(target).hex, (), 'pinned-r3-roleless-uuid'))
        self.assertEqual(inspect(blob=same_logical, volumes=[explicit]).selection, 'explicit-data-role')
        for inputs, regex in (
            (dict(volumes=[foreign]), 'volume UUID'),
            (dict(volumes=[roleless, dict(roleless, APFSVolumeUUID=target.upper())]), 'volume UUID'),
            (dict(volumes=[dict(roleless, APFSVolumeUUID=str(uuid.UUID(int=0)))]), 'volume UUID'),
            (dict(containers=[dict(container, PhysicalStores=[{'DeviceIdentifier': 'disk9'}])]), 'container'),
            (dict(containers=[container, container]), 'container'),
            (dict(blob=same_logical), 'Data role'),
            (dict(logical_hex=h(b'different logical bytes').hex()), 'logical identity'),
            (dict(size=2*BLOCK), 'logical identity'),
            (dict(volumes=[roleless, explicit]), 'explicit APFS Data role'),
        ):
            with self.subTest(inputs=list(inputs), regex=regex), self.assertRaisesRegex(ValueError, regex):
                inspect(**inputs)
        for malformed in (None, '', {}, (), ['System'], ['Data']):
            with self.subTest(roles=malformed), self.assertRaisesRegex(ValueError, 'Roles|Data role'):
                inspect(volumes=[dict(roleless, Roles=malformed)])
        with self.assertRaisesRegex(ValueError, 'Roles'):
            inspect(volumes=[{k: v for k, v in roleless.items() if k != 'Roles'}])

    def test_normal_snapshot_gate_leaves_root_trace_unchanged(self):
        generation = object()
        good = self.evidence_fixture(e.Source.NORMAL, generation, self.obs)
        no_backup = self.evidence_fixture(e.Source.NORMAL, generation, self.obs, backup=False)
        other_medium = replace(good, observation=replace(self.obs, manufacturer_id_bytes=b'\x23\x01'))
        stale = replace(good, generation=object())
        stale_backup = replace(good, reads=(*good.reads[:-1], replace(good.reads[-1], generation=object())))
        disk = dict(self.disk)
        back_lba = TOTAL - 5
        entry_block = bytearray(disk[back_lba])
        entry_block[128 + 48] ^= 1
        disk[back_lba] = entry_block
        back_header = bytearray(disk[TOTAL - 1])
        table = b''.join(disk[i] for i in range(back_lba, TOTAL - 1))
        struct.pack_into('<I', back_header, 88, zlib.crc32(table))
        crc_header(back_header)
        disk[TOTAL - 1] = back_header
        other_backup = self.evidence_fixture(e.Source.NORMAL, generation, self.obs, disk=disk)

        def boot(snapshot):
            lu = FaultLU({**self.disk, USER + 1: bytes([1]) * BLOCK})
            lu.read(1, 1)
            lu.read(2, 4)
            lu.read(USER, 1)
            # The model's root publication is independent of Data comparison.
            states = ['readonly-root-published']
            result = None
            if snapshot is not None:
                result = e.compare_normal(snapshot, generation, self.envelope, self.pin,
                                          self.anchor, self.crypto)
            root_page = lu.read(USER + 1, 1)
            return result, (lu.calls, states, root_page)

        _, baseline = boot(None)
        for label, snapshot, expected in (
            ('no backup', no_backup, e.Result.MISSING),
            ('no media/capacity/seed receipt', replace(good, observation=None), e.Result.MISSING),
            ('different media only', other_medium, e.Result.MISMATCH),
            ('different backup only', other_backup, e.Result.MISMATCH),
            ('different host generation', stale, e.Result.STALE),
            ('stale backup from another host', stale_backup, e.Result.STALE),
            ('matches, still no grant', good, e.Result.MATCH_NO_GRANT),
        ):
            with self.subTest(label=label):
                result, trace = boot(snapshot)
                self.assertEqual(result, expected)
                self.assertEqual(trace, baseline)

    def test_fixed_vector(self):
        gold = json.loads(Path(__file__).with_name('enuma_store_v1_golden.json').read_text())
        body, anchor, sig = (bytes.fromhex(gold[key]) for key in ('body', 'anchor', 'signature'))
        self.assertEqual(len(body + sig), 840)
        self.assertEqual(h(body).hex(), gold['body_sha256'])
        self.assertEqual(h(body + sig).hex(), gold['envelope_sha256'])
        self.assertEqual(p.overlay_digest(body).hex(), gold['overlay_sha256'])
        fields = p.decode(body)
        self.assertEqual(p.encode(fields), body)
        for name, expected in gold['integers'].items():
            self.assertEqual(fields[name], expected, name)
        media = gold['media']
        expected = bytes.fromhex(media['sha256'])
        self.assertEqual(body[88:120], expected)
        self.assertEqual(fields['mediaIDHash'], expected)
        self.assertEqual(p.media_digest(bytes.fromhex(media['manufacturer_id']),
                                        bytes.fromhex(media['serial_descriptor'])), expected)
        for name, start, end in (('osPolicySHA384', 272, 320), ('systemOsPolicySHA384', 320, 368)):
            expected = bytes.fromhex(gold['policy_sha384'][name])
            self.assertEqual(body[start:end], expected, f'{name} slice')
            self.assertEqual(fields[name], expected, f'{name} decoded')
        self.assertEqual(fields['anchorSHA256'], p.anchor_digest(anchor))
        self.assertEqual(self.crypto.signature(anchor, body, len(body), sig), 1)
        self.assertEqual(gpt.snapshot(FaultLU(self.disk).read, TOTAL)[2].hex(), gold['gpt_sha256'])

    def test_fixed_vector_rejects_swapped_policy_offsets(self):
        gold = json.loads(Path(__file__).with_name('enuma_store_v1_golden.json').read_text())
        body = bytes.fromhex(gold['body'])
        swapped = {'osPolicySHA384': p.FORMATS['systemOsPolicySHA384'],
                   'systemOsPolicySHA384': p.FORMATS['osPolicySHA384']}
        with patch.dict(p.FORMATS, swapped):
            self.assertEqual(p.encode(p.decode(body)), body)
            self.assertEqual(p.overlay_digest(body).hex(), gold['overlay_sha256'])
            with self.assertRaisesRegex(AssertionError, 'osPolicySHA384 decoded'):
                self.test_fixed_vector()

    def test_envelope_failure_no_reads(self):
        variants = [b'', self.envelope[:-1], self.envelope + b'\0',
                    b'X' + self.envelope[1:], self.envelope[:-1] + bytes([self.envelope[-1] ^ 1])]
        for bad in variants:
            with self.subTest(size=len(bad)):
                lu = FaultLU(self.disk)
                with self.assertRaises(ValueError):
                    self.verify(envelope=bad, backend=lu)
                self.assertEqual(lu.calls, [])
        with self.assertRaisesRegex(ValueError, 'anchor'):
            self.verify(anchor=self.anchor[:-1] + b'\x03')

    def test_legacy_media_digest_rejected_before_reads(self):
        # Sign the old framing with the current test key and pin the complete envelope.
        raw = self.obs.manufacturer_id_bytes + self.obs.serial_descriptor
        old = h(b'ENUUFS01' + struct.pack('<I', len(raw)) + raw)
        legacy = self.signed(p.encode(p.decode(self.body) | {'mediaIDHash': old}))
        lu = FaultLU(self.disk)
        with self.assertRaisesRegex(ValueError, 'observation mismatch: media identity'):
            self.verify(envelope=legacy, pin=self.pin_for(legacy), backend=lu)
        self.assertEqual(lu.calls, [])

    def test_media_descriptor_validated_before_reads(self):
        for vendor, serial in (
            (b'\x01', self.obs.serial_descriptor), (b'\x01\x23', b''),
            (b'\x01\x23', bytes.fromhex('04040041')), (b'\x01\x23', bytes.fromhex('06050041')),
            (b'\x01\x23', bytes.fromhex('0505004100')), (b'\x01\x23', b'\x00\x05' + bytes(254)),
        ):
            lu = FaultLU(self.disk)
            with self.subTest(vendor=vendor, serial=serial), self.assertRaisesRegex(ValueError, 'media descriptor encoding'):
                self.verify(backend=lu, obs=replace(self.obs, manufacturer_id_bytes=vendor, serial_descriptor=serial))
            self.assertEqual(lu.calls, [])

    def test_signed_observation_mismatch(self):
        original = p.decode(self.body)
        changes = dict(
            mediaIDHash=h(b'other'), gptSnapshotSHA256=h(b'other'), rootManifestSHA256=h(b'other'),
            seedSHA256=h(b'other'), dataVolumeUUID=uuid.UUID(int=21).bytes, lunBlockCount=TOTAL + 1,
            partitionTypeGUID=uuid.UUID(int=22).bytes, partitionGUID=uuid.UUID(int=23).bytes,
            diskGUID=uuid.UUID(int=24).bytes, partFirst=257, partEnd=65530, storeFirst=65015,
            storeEnd=65018, reserveBlocks=513, imageBytes=4 * BLOCK, seedLogicalBytes=2 * BLOCK,
            seedHashKind=2, osPolicySHA384=bytes(48), systemOsPolicySHA384=bytes(48))
        for name, value in changes.items():
            with self.subTest(name=name):
                envelope = self.signed(p.encode(original | {name: value}))
                with self.assertRaisesRegex(ValueError, 'observation mismatch'):
                    self.verify(envelope=envelope, pin=self.pin_for(envelope))

    def test_epoch_and_full_pin(self):
        fields = p.decode(self.body)
        old = self.signed(p.encode(fields | {'policyEpoch': 1}))
        variant = self.signed(p.encode(fields | {'overlayUUID': uuid.UUID(int=30).bytes}))
        other_install = self.signed(p.encode(fields | {'installUUID': uuid.UUID(int=40).bytes}))
        for envelope in (old, variant, other_install):
            with self.subTest(envelope=h(envelope).hex()):
                lu = FaultLU(self.disk)
                with self.assertRaisesRegex(ValueError, 'placement pin'):
                    self.verify(envelope=envelope, backend=lu)
                self.assertEqual(lu.calls, [])
        self.verify(envelope=variant, pin=self.pin_for(variant))
        self.verify(envelope=old, pin=self.pin_for(old))  # old image + old pin replay counterexample
        self.assertEqual(p.overlay_digest(old[:456]), p.overlay_digest(self.body))

    def test_policy_and_manifest_chain(self):
        obs = replace(self.obs, os_policy=self.obs.systemos_policy, systemos_policy=self.obs.os_policy)
        with self.assertRaisesRegex(ValueError, 'policy/manifest mismatch'):
            self.verify(obs=obs)
        obs = replace(self.obs, os_policy=self.obs.os_policy[:-1] + bytes([self.obs.os_policy[-1] ^ 1]))
        with self.assertRaisesRegex(ValueError, 'root policy envelope'):
            self.verify(obs=obs)
        lu = FaultLU(self.disk)
        root = bytearray(self.root)
        root[4000] ^= 1
        root[4064:] = h(root[:4064])
        lu.blocks[USER] = bytes(root)
        with self.assertRaisesRegex(ValueError, 'observation mismatch'):
            self.verify(backend=lu)

    def test_root_arithmetic_before_window_calc(self):
        for offset, fmt, value in (
            (12, '<I', 2**32 - 1), (16, '<Q', 2**64 - BLOCK),
            (56, '<Q', 2**64 - BLOCK), (64, '<Q', 2**64 - BLOCK),
            (24 + 128 + 32, '<Q', BLOCK), (24 + 48, '<I', 4096),
        ):
            with self.subTest(offset=offset, value=value):
                lu = FaultLU(self.disk)
                root = bytearray(self.root)
                struct.pack_into(fmt, root, offset, value)
                root[4064:] = h(root[:4064])
                lu.blocks[USER] = bytes(root)
                with self.assertRaisesRegex(ValueError, 'root'):
                    self.verify(backend=lu)

    def test_independent_observation_changes(self):
        for obs, regex in (
            (replace(self.obs, last_lba=gpt.MAX_LBA), 'capacity/block'),
            (replace(self.obs, logical_block_bytes=512), 'capacity/block'),
            (replace(self.obs, reserve_blocks=0), 'observation mismatch'),
            (replace(self.obs, manufacturer_id_bytes=bytes.fromhex('2301')), 'observation mismatch'),
            (replace(self.obs, seed_sha256=h(b'different seed')), 'observation mismatch'),
            (replace(self.obs, seed_bytes=2 * BLOCK, seed_sha256=h(bytes(2 * BLOCK))), 'observation mismatch'),
        ):
            with self.subTest(expected=regex), self.assertRaisesRegex(ValueError, regex):
                self.verify(obs=obs)
        larger = 2 * TOTAL
        with self.assertRaisesRegex(ValueError, 'observation mismatch'):
            self.verify(backend=FaultLU(fixture(self.root, total=larger)), obs=replace(self.obs, last_lba=larger - 1))

    def test_faults_do_not_sign_or_write(self):
        order = [1, TOTAL - 1, 2, TOTAL - 5, USER]
        for i, lba in enumerate(order):
            for short in (False, True):
                with self.subTest(lba=lba, short=short):
                    lu = FaultLU(self.disk, fault=lba, short=short)
                    before = dict(lu.blocks)
                    with self.assertRaises((OSError, ValueError)):
                        p.sign_checked(self.body, INSTALL, 2, self.anchor, lu.read, self.obs,
                                       self.crypto, self.private, self.public,
                                       lambda *args: self.fail('signature attempted after bad read'))
                    self.assertEqual([call[0] for call in lu.calls], order[:i + 1])
                    self.assertEqual(lu.blocks, before)
                    lu.calls.clear()
                    with self.assertRaises((OSError, ValueError)):
                        self.verify(backend=lu)
                    self.assertEqual([call[0] for call in lu.calls], order[:i + 1])
                    self.assertEqual(lu.blocks, before)

    def test_observation_failure_does_not_sign(self):
        with self.assertRaisesRegex(ValueError, 'observation mismatch'):
            p.sign_checked(self.body, INSTALL, 2, self.anchor, FaultLU(self.disk).read,
                           replace(self.obs, data_uuid=uuid.UUID(int=32).bytes),
                           self.crypto, self.private, self.public,
                           lambda *args: self.fail('signature attempted after seed mismatch'))

    def test_bad_gpt_header_extents_before_array_read(self):
        for lba, offset, fmt, value in (
            (1, 72, '<Q', 0), (1, 72, '<Q', 1), (1, 72, '<Q', 3),
            (1, 72, '<Q', 6), (1, 72, '<Q', TOTAL - 5), (1, 72, '<Q', 2**64 - 1),
            (TOTAL - 1, 72, '<Q', 2), (TOTAL - 1, 72, '<Q', TOTAL - 6),
            (TOTAL - 1, 72, '<Q', TOTAL - 4), (TOTAL - 1, 72, '<Q', TOTAL - 1),
            (TOTAL - 1, 72, '<Q', TOTAL), (1, 80, '<I', 2**32 - 1),
            (1, 84, '<I', 2**32 - 1), (1, 32, '<Q', TOTAL),
            (1, 40, '<Q', 1), (1, 48, '<Q', TOTAL - 1),
        ):
            with self.subTest(lba=lba, offset=offset, value=value):
                lu = FaultLU(self.disk)
                header = bytearray(lu.blocks[lba])
                struct.pack_into(fmt, header, offset, value)
                crc_header(header)
                lu.blocks[lba] = bytes(header)
                with self.assertRaises(ValueError):
                    self.verify(backend=lu)
                self.assertTrue(all(count == 1 and start in (1, TOTAL - 1) for start, count in lu.calls))

    def test_gpt_exact_hash_and_partition_checks(self):
        for offset, data, regex in (
            (144, bytes(16), 'missing partition GUID'),
            (144, uuid.UUID(int=1).bytes_le, 'duplicate partition GUID'),
            (128, bytes(16), 'unused GPT entry'),
            (160, struct.pack('<Q', 255), 'overlapping partitions'),
            (168, struct.pack('<Q', TOTAL - 5), 'outside GPT usable'),
            (56, 'userdata'.encode('utf-16-le') + b'\0\0', 'duplicate userdata'),
            (128, uuid.UUID(int=77).bytes_le, 'observation mismatch'),
        ):
            with self.subTest(offset=offset, data=data.hex()):
                lu = FaultLU(self.disk)
                table = bytearray(b''.join(lu.blocks[i] for i in range(2, 6)))
                table[offset:offset + len(data)] = data
                for start in (2, TOTAL - 5):
                    for i in range(4):
                        lu.blocks[start + i] = bytes(table[i * BLOCK:(i + 1) * BLOCK])
                for lba in (1, TOTAL - 1):
                    header = bytearray(lu.blocks[lba])
                    struct.pack_into('<I', header, 88, zlib.crc32(table))
                    crc_header(header)
                    lu.blocks[lba] = bytes(header)
                with self.assertRaisesRegex(ValueError, regex):
                    self.verify(backend=lu)

    def test_gpt_copy_mismatch_crc_and_padding(self):
        lu = FaultLU(self.disk)
        backup = TOTAL - 5
        lu.blocks[backup] = b'X' + lu.blocks[backup][1:]
        with self.assertRaisesRegex(ValueError, 'CRC or copy mismatch'):
            self.verify(backend=lu)
        lu = FaultLU(self.disk)
        header = bytearray(lu.blocks[TOTAL - 1])
        header[56] ^= 1
        crc_header(header)
        lu.blocks[TOTAL - 1] = bytes(header)
        with self.assertRaisesRegex(ValueError, 'disagree'):
            self.verify(backend=lu)
        lu = FaultLU(fixture(self.root, count=2))
        before = gpt.snapshot(lu.read, TOTAL)[2]
        for lba, boundary in ((1, 92), (backup, 256)):
            raw = lu.blocks[lba]
            lu.blocks[lba] = raw[:boundary] + b'X' + raw[boundary + 1:]
        self.assertEqual(gpt.snapshot(lu.read, TOTAL)[2], before)

    def test_capacity_transfer_and_geometry_limits(self):
        max_lba = 2**32 - 1
        self.assertEqual(gpt.lu_blocks(max_lba - 1, BLOCK), max_lba)
        self.assertEqual(gpt.read10_extent(max_lba, 1, max_lba + 1), (max_lba * BLOCK, BLOCK))
        self.assertEqual(gpt.read10_extent(0, 65535, 65535), (0, 65535 * BLOCK))
        for args in ((max_lba, 2, max_lba + 1), (0, 65536, 65536), (0, 0, 65536),
                     (-1, 1, 6), (7, 2, 8), (2**64, 1, 2**64 + 1), (0, 2**64, 1)):
            with self.subTest(args=args), self.assertRaises(ValueError):
                gpt.read10_extent(*args)
        for lba, block in ((0, BLOCK), (max_lba, BLOCK), (2**64 - 1, BLOCK), (TOTAL, 512)):
            with self.subTest(lba=lba, block=block), self.assertRaises(ValueError):
                gpt.lu_blocks(lba, block)
        args = (100, 1128, 1128, BLOCK, 0, BLOCK)
        self.assertEqual(p.store_window(*args), (1125, 1128))
        for index, value in ((1, 1127), (3, 2**64), (4, 2**64), (5, 2**64),
                             (5, 2**64 - BLOCK), (4, 16384 * 256 + 1), (5, BLOCK + 1)):
            bad = list(args)
            bad[index] = value
            with self.subTest(index=index, value=value), self.assertRaises(ValueError):
                p.store_window(*bad)
        for name, value in [('seedLogicalBytes', 2**64), ('policyEpoch', 2**64), ('seedHashKind', 2**32),
                            ('dataVolumeUUID', bytes(17))]:
            with self.subTest(name=name), self.assertRaises(ValueError):
                p.encode(p.decode(self.body) | {name: value})

    def test_large_seed_identity_kind_and_bitmap_rounding(self):
        total = 1 << 21
        lu = FaultLU(fixture(self.root, total=total))
        size = (1 << 31) + BLOCK
        sparse_hash = h(b'SHNGSEED2' + struct.pack('<Q', size))
        obs = replace(self.obs, last_lba=total - 1, seed_bytes=size, seed_kind=2, seed_sha256=sparse_hash)
        fields = p.decode(p.observed_body(lu.read, obs, self.crypto, self.anchor, INSTALL, 2, OVERLAY))
        self.assertEqual(fields['storeEnd'] - fields['storeFirst'], size // BLOCK + 17 + 1)
        with self.assertRaisesRegex(ValueError, 'seed identity'):
            p.observed_body(lu.read, replace(obs, seed_kind=1), self.crypto, self.anchor, INSTALL, 2, OVERLAY)


if __name__ == '__main__':
    unittest.main()
