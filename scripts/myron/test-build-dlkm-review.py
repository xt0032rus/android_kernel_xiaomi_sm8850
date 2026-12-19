#!/usr/bin/env python3
"""Tests for DLKM review image helpers."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('dlkm', Path(__file__).with_name('build-dlkm-review.py'))
dlkm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dlkm)


class DlkmTests(unittest.TestCase):
    def test_system_inode_count_reserves_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp)
            (tree / 'module.ko').touch()
            self.assertEqual(dlkm.system_inode_count(tree, 160), '160')
            with self.assertRaises(ValueError):
                dlkm.system_inode_count(tree, 33)

    def test_fs_config_preserves_existing_and_adds_modules(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = root / 'tree'
            (tree / 'lib/modules').mkdir(parents=True)
            (tree / 'lib/modules/old.ko').touch()
            (tree / 'lib/modules/new.ko').touch()
            source = root / 'config'
            source.write_text(' 0 0 755 capabilities=0x0\n'
                              'system_dlkm/lib/modules/old.ko 1 2 640 capabilities=0x0\n')
            result = dlkm.fs_config(source, tree, 'system_dlkm')
            self.assertIn('old.ko 1 2 640', result)
            self.assertIn('new.ko 0 0 644', result)

    def test_raw_ext4_validation(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'image'
            path.write_bytes(bytes(1080) + bytes.fromhex('53ef'))
            dlkm.check_raw_ext4(path)
            path.write_bytes(bytes(1082))
            with self.assertRaises(ValueError):
                dlkm.check_raw_ext4(path)


if __name__ == '__main__':
    unittest.main()
