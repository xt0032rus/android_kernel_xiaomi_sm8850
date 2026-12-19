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
        for part in ('boot', 'vendor_boot', 'vendor_dlkm', 'system_dlkm'):
            data = bytearray(4096)
            if part == 'boot':
                data[:8] = b'ANDROID!'
            elif part == 'vendor_boot':
                data[:8] = b'VNDRBOOT'
            else:
                data[1080:1082] = b'\x53\xef'
            path = self.root / (part + '.img')
            path.write_bytes(data)
            images[part] = {'path': path.name, 'partition_size': len(data),
                            'sha256': hashlib.sha256(data).hexdigest()}
        self.manifest = {'device': 'myron', 'kernel_release': '6.18.32-test',
                         'images': images, 'base_sha256': {
            'boot': 'a' * 64, 'vendor_boot': 'b' * 64}}

    def run_tool(self):
        manifest = self.root / 'manifest.json'
        manifest.write_text(json.dumps(self.manifest))
        return subprocess.run(['python3', str(TOOL), '--manifest', str(manifest),
                               '--output', str(self.root / 'test.zip')],
                              capture_output=True, text=True)

    def test_archive(self):
        result = self.run_tool()
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.root / 'test.zip') as archive:
            self.assertIn('META-INF/com/google/android/update-binary', archive.namelist())
            for part, image in self.manifest['images'].items():
                data = archive.read(f'kernel/{part}.img')
                self.assertEqual(hashlib.sha256(data).hexdigest(), image['sha256'])

    def test_rejects_bad_hash(self):
        self.manifest['images']['boot']['sha256'] = '0' * 64
        self.assertNotEqual(self.run_tool().returncode, 0)
        self.assertFalse((self.root / 'test.zip').exists())

    def test_rejects_missing_base_hashes(self):
        del self.manifest['base_sha256']
        self.assertNotEqual(self.run_tool().returncode, 0)

    def test_rejects_wrong_device(self):
        self.manifest['device'] = 'other'
        self.assertNotEqual(self.run_tool().returncode, 0)


if __name__ == '__main__':
    unittest.main()
