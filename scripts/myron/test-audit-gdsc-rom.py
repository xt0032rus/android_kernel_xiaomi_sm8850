#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('audit_gdsc', Path(__file__).with_name('audit-gdsc-rom.py'))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


class SymbolTests(unittest.TestCase):
    def test_only_exported_global_symbols(self):
        symbols = '0 r __ksymtab_strings\n0 r __ksymtab_foo\n0 r __ksymtab_private\n'
        globals_ = '0 T foo\n0 T other\n'
        self.assertEqual(audit.exported(symbols, globals_), {'foo'})

    def test_undefined(self):
        self.assertEqual(audit.undefined('                 U foo\n                 w bar\n'), {'foo', 'bar'})


if __name__ == '__main__':
    unittest.main()
