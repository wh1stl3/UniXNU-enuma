#!/usr/bin/env python3
"""Compile and run the isolated media identity fixture in three macro modes."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).with_name('enuma_ufs_media_identity_host.cpp')
CXX = os.environ.get('CXX', 'clang++')


class MediaIdentityFixture(unittest.TestCase):
    def run_mode(self, definitions, enabled, observation):
        with tempfile.TemporaryDirectory(prefix='enuma-ufs-media-') as tmp:
            exe = Path(tmp) / 'fixture'
            common = [CXX, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                      '-Wno-unused-function', '-Wno-unused-variable', *definitions]
            subprocess.run([*common, '-fsanitize=address,undefined', '-fno-pie', '-no-pie',
                            '-fno-omit-frame-pointer', '-O0', '-g', str(SOURCE),
                            '-lcrypto', '-o', str(exe)], check=True)
            result = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('synthetic media identity and transport: OK' if enabled
                          else 'media identity diagnostic: disabled', result.stdout)
            preprocessed = subprocess.run([*common, '-E', '-P', str(SOURCE)], check=True,
                                          text=True, capture_output=True).stdout
            self.assertEqual('static IOReturn hostInspectMediaIdentity (' in preprocessed, enabled)
            for name in ('hostNop', 'hostQueryRead', 'hostRead4k'):
                self.assertEqual('static IOReturn ' + name + ' (' in preprocessed, not observation)

    def test_default_off(self):
        self.run_mode(['-DNATIVE_UFS_OBSERVATION_ONLY=0'], False, False)

    def test_diagnostic(self):
        self.run_mode(['-DNATIVE_UFS_OBSERVATION_ONLY=0',
                       '-DNATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC=1'], True, False)

    def test_observation_only(self):
        self.run_mode(['-DNATIVE_UFS_OBSERVATION_ONLY=1',
                       '-DNATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC=1'], True, True)


if __name__ == '__main__':
    unittest.main()
