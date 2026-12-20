#!/usr/bin/env python3
"""Exercise restore packaging without touching block devices."""
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile

TOOL = Path(__file__).with_name('make-restore-zip.py')
PARTS = ('boot', 'vendor_boot', 'system_dlkm', 'vendor_dlkm', 'vbmeta', 'vbmeta_system')


def sha(data):
    return hashlib.sha256(data).hexdigest()


class RestorePackagingTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.manifest = {'device': 'myron', 'experimental_installation': True,
                         'offline_avb_verified': True, 'images': {}, 'base_sha256': {}}
        for part in PARTS:
            data = (part.encode() * 20)[:100]
            (self.root / (part + '.img')).write_bytes(data)
            padded = data.ljust(128, b'\0') if part.startswith('vbmeta') else data
            self.manifest['base_sha256'][part] = sha(padded)
            self.manifest['images'][part] = {'partition_size': len(padded), 'sha256': 'a' * 64}

    def run_tool(self, *options):
        path = self.root / 'manifest.json'
        path.write_text(json.dumps(self.manifest))
        return subprocess.run(['python3', str(TOOL), '--install-manifest', str(path),
                               '--original-images', str(self.root), '--output',
                               str(self.root / 'restore.zip'), *options],
                              capture_output=True, text=True)

    def test_padding_requires_opt_in(self):
        self.assertNotEqual(self.run_tool().returncode, 0)
        self.assertFalse((self.root / 'restore.zip').exists())

    def test_restore_contents(self):
        result = self.run_tool('--zero-pad-vbmeta')
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.root / 'restore.zip') as archive:
            self.assertIsNone(archive.testzip())
            for part in PARTS:
                self.assertEqual(sha(archive.read(f'kernel/{part}.img')),
                                 self.manifest['base_sha256'][part])
                self.assertEqual(archive.read(f'kernel/{part}.base-sha256').strip(), b'a' * 64)
            self.assertIn(b'More than one unrecognized partition',
                          archive.read('META-INF/com/google/android/update-binary'))

    def test_rejects_modified_original(self):
        (self.root / 'boot.img').write_bytes(b'x' * 100)
        self.assertNotEqual(self.run_tool('--zero-pad-vbmeta').returncode, 0)

    def test_rejects_unverified_manifest(self):
        self.manifest['offline_avb_verified'] = False
        self.assertNotEqual(self.run_tool('--zero-pad-vbmeta').returncode, 0)


if __name__ == '__main__':
    unittest.main()
