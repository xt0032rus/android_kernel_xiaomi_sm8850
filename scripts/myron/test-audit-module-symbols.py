#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('audit_module_symbols',
    Path(__file__).with_name('audit-module-symbols.py'))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


class AuditTest(unittest.TestCase):
    def test_detects_conflicts_and_missing_imports(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            symvers = root / 'Module.symvers'
            symvers.write_text('0x01 core vmlinux EXPORT_SYMBOL\n')
            (root / 'a.ko').touch()
            (root / 'b.ko').touch()
            data = {
                ('a.ko', 'exports'): [('0x02', 'dup')],
                ('b.ko', 'exports'): [('0x03', 'dup')],
                ('a.ko', 'modversions'): [('0xff', 'core'), ('0x01', 'absent')],
                ('b.ko', 'modversions'): [('0x01', 'module_layout')],
            }
            with patch.object(audit, 'symbols', side_effect=lambda p, f: data[p.name, f]):
                result = audit.audit(symvers, root)
            self.assertIn('dup', result['duplicates'])
            self.assertEqual(len(result['mismatches']), 1)
            self.assertEqual(result['unresolved'], [('a.ko', 'absent')])


if __name__ == '__main__':
    unittest.main()
