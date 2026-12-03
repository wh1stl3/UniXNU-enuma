#!/usr/bin/env python3
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))
import enuma_store_provider as selection


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class StoreProviderTests(unittest.TestCase):
    def test_board_choice_and_invalid_value(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch.dict(os.environ, UNIXNU_DEVICE=temp):
            board = Path(temp) / 'board.toml'
            for value in ('stub', 'r64'):
                board.write_text(f'[kernel]\nstore_provider = "{value}"\n')
                self.assertEqual(selection.selected(), value)
            board.write_text('[kernel]\nstore_provider = "other"\n')
            with self.assertRaisesRegex(ValueError, 'invalid kernel.store_provider'):
                selection.selected()

    def test_stale_ram_member_is_rejected(self):
        with mock.patch.object(selection.subprocess, 'check_output', return_value='NativeRamBlock.o\n'):
            selection.require_fresh_ram_archive(Path('libRamBlock.a'))
        with mock.patch.object(selection.subprocess, 'check_output',
                               return_value='NativeRamBlock.o\nEnumaRamBlockStore.o\n'):
            with self.assertRaisesRegex(ValueError, 'stale EnumaRamBlockStore.o'):
                selection.require_fresh_ram_archive(Path('libRamBlock.a'))

    def test_ram_stub_only_for_stub_selection(self):
        module = load('ram_store', 'build-enuma-ram-block-store.py')
        with tempfile.TemporaryDirectory() as temp:
            module.ROOT = Path(temp)
            out = module.ROOT / 'build/ram-block'
            out.mkdir(parents=True)
            (out / 'compile-command.json').write_text(json.dumps(
                ['clang', '/tree/NativeRamBlock.cpp', '-o', '/tree/NativeRamBlock.o']))
            record = module.ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
            record.parent.mkdir(parents=True)
            record.write_text(json.dumps({'directory': temp}))
            with mock.patch.object(module, 'require_fresh_ram_archive') as fresh, \
                    mock.patch.object(module, 'selected', return_value='r64'), \
                    mock.patch.object(module.subprocess, 'run') as run:
                module.main()
                fresh.assert_called_once_with(out / 'libRamBlock.a')
                run.assert_not_called()
            with mock.patch.object(module, 'require_fresh_ram_archive'), \
                    mock.patch.object(module, 'selected', return_value='stub'), \
                    mock.patch.object(module.subprocess, 'run') as run:
                module.main()
                self.assertEqual(run.call_count, 2)
                self.assertEqual(run.call_args_list[1].args[0][0:3], ['xcrun', 'ar', 'rcs'])
                self.assertEqual(run.call_args_list[1].args[0][-1], out / 'EnumaRamBlockStore.o')

    def test_verified_root_is_skipped_for_stub(self):
        module = load('verified_root_archive', 'build-enuma-verified-root-archive.py')
        with mock.patch.object(module, 'selected', return_value='stub'), \
                mock.patch.object(module.subprocess, 'run') as run:
            module.main()
            run.assert_not_called()
        with mock.patch.object(module, 'selected', return_value='r64'), \
                mock.patch.dict(os.environ, {'UNIXNU_DEVICE': '/device'}, clear=True):
            with self.assertRaisesRegex(KeyError, 'ENUMA_VERIFIED_ROOT_OS_REPORT'):
                module.main()

    def test_replace_r64_dispatch(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            scripts = root / 'scripts'
            scripts.mkdir()
            (scripts / 'enuma_store_provider.py').write_text(
                'import os\nprint(os.environ["TEST_PROVIDER"])\n')
            (scripts / 'check-enuma-ufs-store-symbols.py').write_text(
                'from pathlib import Path\nPath("stub-audited").touch()\n')
            (scripts / 'build-enuma-r64-observation.py').write_text(
                'from pathlib import Path\nPath("r64-built").touch()\n')
            script = SCRIPTS / 'replace-sheng-ufs-r64.sh'
            for provider, expected in (('stub', 'stub-audited'), ('r64', 'r64-built')):
                with self.subTest(provider=provider):
                    work = root / provider
                    work.mkdir()
                    env = dict(os.environ, UNIXNU_DEVICE=temp, TEST_PROVIDER=provider)
                    result = subprocess.run(['bash', str(script)], cwd=work, env=env,
                                            capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual([p.name for p in work.iterdir()], [expected])
            (scripts / 'check-enuma-ufs-store-symbols.py').write_text('raise SystemExit(1)\n')
            failed = root / 'failed'
            failed.mkdir()
            result = subprocess.run(['bash', str(script)], cwd=failed,
                                    env=dict(os.environ, UNIXNU_DEVICE=temp, TEST_PROVIDER='stub'),
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(list(failed.iterdir()), [])


if __name__ == '__main__':
    unittest.main()
