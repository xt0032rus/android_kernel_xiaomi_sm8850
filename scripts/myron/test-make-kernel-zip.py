#!/usr/bin/env python3
"""Exercise packaging with synthetic images. No recovery writes are performed."""
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile

TOOL = Path(__file__).with_name('make-kernel-zip.py')


class PackagingTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        images = {}
        parts = ('boot', 'vendor_boot', 'vendor_dlkm', 'system_dlkm', 'vbmeta', 'vbmeta_system')
        for part in parts:
            data = bytearray(4096)
            if part == 'boot':
                data[:8] = b'ANDROID!'
            elif part == 'vendor_boot':
                data[:8] = b'VNDRBOOT'
            elif part.startswith('vbmeta'):
                data[:4] = b'AVB0'
            else:
                data[1080:1082] = b'\x53\xef'
            path = self.root / (part + '.img')
            path.write_bytes(data)
            images[part] = {'path': path.name, 'partition_size': len(data),
                            'sha256': hashlib.sha256(data).hexdigest()}
        self.manifest = {'device': 'myron', 'kernel_release': '6.18.32-test',
                         'images': images, 'base_sha256': {part: 'a' * 64 for part in parts}}

    def run_tool(self, *options):
        manifest = self.root / 'manifest.json'
        manifest.write_text(json.dumps(self.manifest))
        return subprocess.run(['python3', str(TOOL), '--manifest', str(manifest),
                               '--output', str(self.root / 'test.zip'), *options],
                              capture_output=True, text=True)

    def test_archive(self):
        result = self.run_tool()
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.root / 'test.zip') as archive:
            self.assertIn('META-INF/com/google/android/update-binary', archive.namelist())
            for part, image in self.manifest['images'].items():
                data = archive.read(f'kernel/{part}.img')
                self.assertEqual(hashlib.sha256(data).hexdigest(), image['sha256'])
                self.assertIn(f'kernel/{part}.base-sha256', archive.namelist())

    def test_rejects_bad_hash(self):
        self.manifest['images']['boot']['sha256'] = '0' * 64
        self.assertNotEqual(self.run_tool().returncode, 0)
        self.assertFalse((self.root / 'test.zip').exists())

    def test_rejects_review_images(self):
        self.manifest['flashable'] = False
        result = self.run_tool()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('non-flashable', result.stderr)
        self.assertFalse((self.root / 'test.zip').exists())

    def test_experimental_requires_explicit_opt_in_and_avb(self):
        self.manifest.update(flashable=False, experimental_installation=True,
                             offline_avb_verified=True)
        self.assertNotEqual(self.run_tool().returncode, 0)
        self.manifest['offline_avb_verified'] = False
        self.assertNotEqual(self.run_tool('--experimental').returncode, 0)
        self.manifest['offline_avb_verified'] = True
        result = self.run_tool('--experimental')
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.root / 'test.zip') as archive:
            script = archive.read('META-INF/com/google/android/update-binary')
            self.assertIn(b'Readback mismatch', script)

    def test_rejects_missing_base_hashes(self):
        del self.manifest['base_sha256']
        self.assertNotEqual(self.run_tool().returncode, 0)

    def test_rejects_missing_avb_metadata(self):
        del self.manifest['images']['vbmeta']
        self.assertNotEqual(self.run_tool().returncode, 0)

    def test_rejects_missing_base_metadata_hash(self):
        del self.manifest['base_sha256']['vbmeta_system']
        self.assertNotEqual(self.run_tool().returncode, 0)

    def test_rejects_wrong_device(self):
        self.manifest['device'] = 'other'
        self.assertNotEqual(self.run_tool().returncode, 0)


if __name__ == '__main__':
    unittest.main()
