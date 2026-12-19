#!/usr/bin/env python3
"""Tests for explicit additions to a ROM load plan."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location(
    'extend', Path(__file__).with_name('extend-rom-load-plan.py'))
extend = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extend)


class ExtendTests(unittest.TestCase):
    def plan(self):
        return {'groups': {
            'vendor': {'modules': {'eud': {'status': 'missing'},
                                   'dep': {'status': 'builtin'}}},
            'recovery': {'modules': {'eud': {'status': 'missing'}}}}}

    def test_dependency_closure(self):
        plan = self.plan()
        extend.extend(plan, {'eud': {'status': 'candidate', 'depends': ['dep']}})
        self.assertEqual(plan['groups']['recovery']['modules']['dep']['status'], 'builtin')
        self.assertFalse(plan['flashable'])

    def test_new_dependency(self):
        plan = self.plan()
        extend.extend(plan, {'eud': {'status': 'candidate', 'depends': ['new']}},
                      {'new': {'status': 'candidate', 'depends': []}})
        self.assertIn('new', plan['groups']['recovery']['modules'])

    def test_reject_unused_dependency(self):
        with self.assertRaisesRegex(ValueError, 'unused dependencies'):
            extend.extend(self.plan(), {'eud': {'status': 'candidate'}},
                          {'new': {'status': 'candidate'}})

    def test_reject_unresolved(self):
        with self.assertRaisesRegex(ValueError, 'no verified candidate'):
            extend.extend(self.plan(), {'eud': {'status': 'candidate', 'depends': ['absent']}})

    def test_reject_existing_candidate(self):
        plan = self.plan()
        plan['groups']['vendor']['modules']['eud']['status'] = 'candidate'
        with self.assertRaisesRegex(ValueError, 'expected only missing'):
            extend.extend(plan, {'eud': {'status': 'candidate'}})


if __name__ == '__main__':
    unittest.main()
