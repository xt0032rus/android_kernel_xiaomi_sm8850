#!/usr/bin/env python3
"""Unit tests for review layout path selection and signature validation."""
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('stage', Path(__file__).with_name('stage-rom-modules.py'))
stage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage)


class StageTests(unittest.TestCase):
    def test_prefer_explicit_path(self):
        paths = {'zram': [Path('a/zram.ko'), Path('b/zram.ko')]}
        self.assertEqual(stage.choose_path('zram', ['a/zram.ko'], paths,
                                           {'zram': Path('b/zram.ko')}), Path('a/zram.ko'))

    def test_prefer_original_load_list(self):
        paths = {'zram': [Path('a/zram.ko'), Path('b/zram.ko')]}
        self.assertEqual(stage.choose_path('zram', ['zram.ko'], paths,
                                           {'zram': Path('b/zram.ko')}), Path('b/zram.ko'))

    def test_ambiguous_path_rejected(self):
        with self.assertRaises(ValueError):
            stage.choose_path('zram', [], {'zram': [Path('a/zram.ko'), Path('b/zram.ko')]}, {})

    def test_new_path(self):
        self.assertEqual(stage.choose_path('new_driver', [], {}, {}),
                         Path('extra/myron/new_driver.ko'))

    def test_changed_payload_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            unsigned = root / 'unsigned'
            signed = root / 'signed'
            unsigned.write_bytes(b'original')
            trailer = struct.pack('>BBBBB3xI', 0, 0, 2, 0, 0, 1)
            signed.write_bytes(b'changed' + b'x' + trailer + stage.MAGIC)
            with self.assertRaisesRegex(ValueError, 'payload differs'):
                stage.verify_signed(signed, unsigned, root / 'cert', root)


if __name__ == '__main__':
    unittest.main()
