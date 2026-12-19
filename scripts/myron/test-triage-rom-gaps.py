#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('triage', Path(__file__).with_name('triage-rom-gaps.py'))
triage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(triage)


class TriageTests(unittest.TestCase):
    def test_reverse_dependencies(self):
        users = triage.reverse_dependencies({'foo-bar': ['core-lib'], 'baz': ['core_lib']})
        self.assertEqual(users['core_lib'], {'foo_bar', 'baz'})


if __name__ == '__main__':
    unittest.main()
