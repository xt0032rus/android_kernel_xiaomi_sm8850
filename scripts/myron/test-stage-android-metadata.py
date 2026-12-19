#!/usr/bin/env python3
"""Tests for Android module metadata staging."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('metadata', Path(__file__).with_name('stage-android-metadata.py'))
metadata = importlib.util.module_from_spec(spec)
spec.loader.exec_module(metadata)


class MetadataTests(unittest.TestCase):
    def test_absolute_paths_are_line_local(self):
        text = 'system_dlkm/lib/modules/a.ko: system_dlkm/lib/modules/b.ko\nlib/modules/c.ko:\n'
        self.assertEqual(metadata.absolute_dep_paths(text),
                         '/system_dlkm/lib/modules/a.ko: /system_dlkm/lib/modules/b.ko\n/lib/modules/c.ko:\n')

    def test_load_order_and_builtins(self):
        group = {'load_list': ['b.ko', 'builtin.ko', 'a.ko', 'b.ko']}
        self.assertEqual(metadata.load_names(group, {'a', 'b'}, {'a': 'a.ko', 'b': 'b.ko'}),
                         ['b.ko', 'a.ko', 'b.ko'])

    def test_only_candidates(self):
        group = {'modules': {'a': {'status': 'candidate'}, 'b': {'status': 'builtin'},
                             'c': {'status': 'missing'}}}
        self.assertEqual(metadata.candidates(group), {'a'})

    def test_missing_dependency_file_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for part in metadata.PARTS:
                directory = root / part / 'lib/modules'
                directory.mkdir(parents=True)
                (directory / 'modules.dep').write_text('')
            (root / 'system/lib/modules/modules.dep').write_text(
                '/system_dlkm/lib/modules/missing.ko:\n')
            groups = {p: {'modules': {}} for p in (*metadata.PARTS, 'recovery')}
            selected = {p: set() for p in metadata.PARTS}
            with self.assertRaisesRegex(ValueError, 'missing dependency file'):
                metadata.check_dependencies(root, groups, selected)


if __name__ == '__main__':
    unittest.main()
