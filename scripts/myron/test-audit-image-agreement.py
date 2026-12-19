#!/usr/bin/env python3
"""Tests for image agreement parsing."""
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    'agreement', Path(__file__).with_name('audit-image-agreement.py'))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


class AgreementTests(unittest.TestCase):
    def test_sizes(self):
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / 'image'
            image.write_bytes(b'raw')
            self.assertEqual(audit.logical_size(image), 3)
            image.write_bytes(struct.pack('<IHHHHIIII', 0xed26ff3a, 1, 0,
                                          28, 12, 4096, 100, 1, 0))
            self.assertEqual(audit.logical_size(image), 409600)
            image.write_bytes(struct.pack('<I', 0xed26ff3a))
            with self.assertRaises(ValueError):
                audit.logical_size(image)

    def test_descriptors(self):
        info = """Descriptors:
    Chain Partition descriptor:
      Partition Name:          boot
      Rollback Index Location: 3
      Public key (sha1):       abcd
    Hash descriptor:
      Partition Name:          vendor_boot
      Digest:                  1234
    Prop: example -> 'value'
"""
        parsed = audit.descriptors(info)
        self.assertEqual(parsed['boot'][0], 'Chain Partition')
        self.assertEqual(parsed['boot'][1]['Rollback Index Location'], '3')
        self.assertEqual(parsed['vendor_boot'][1]['Digest'], '1234')
        with self.assertRaises(ValueError):
            audit.descriptors(info + '    Hash descriptor:\n      Partition Name: boot\n')


if __name__ == '__main__':
    unittest.main()
