#!/usr/bin/env python3
"""Tests for vendor_boot review ramdisk replacement."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    'vendor_boot_review', Path(__file__).with_name('build-vendor-boot-review.py'))
review = importlib.util.module_from_spec(spec)
spec.loader.exec_module(review)


class RamdiskTests(unittest.TestCase):
    def archive(self):
        return b''.join(review.new_record(name, content, i) for i, (name, content) in enumerate([
            ('init', b'init data'), ('lib/modules', b''),
            ('lib/modules/old.ko', b'old'), ('lib/modules/modules.load', b'old.ko'),
            ('TRAILER!!!', b'')], 1))

    def test_replace(self):
        original = self.archive()
        old = dict(review.records(original))
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / 'new.ko').write_bytes(b'new module')
            (directory / 'modules.load').write_bytes(b'new.ko')
            result = review.replace_modules(original, directory)
        entries = dict(review.records(result))
        self.assertEqual(entries['init'], old['init'])
        self.assertNotIn('lib/modules/old.ko', entries)
        self.assertEqual(entries['lib/modules/new.ko'],
                         review.new_record('lib/modules/new.ko', b'new module', 0x70000001))
        self.assertEqual(len(result) % 512, 0)
        self.assertIn('lib/modules/modules.load', entries)

    def test_reject_invalid(self):
        for data in (b'', self.archive()[:-5], review.new_record('../escape', b'', 1)):
            with self.subTest(data=data[:20]), self.assertRaises(ValueError):
                list(review.records(data))

    def test_reject_unexpected_tree(self):
        original = self.archive().replace(b'old.ko\0', b'bad/xx\0', 1)
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / 'new.ko').write_bytes(b'new')
            with self.assertRaises(ValueError):
                review.replace_modules(original, directory)


if __name__ == '__main__':
    unittest.main()
