#!/usr/bin/env python3
"""Exercise the T1 FDT audit with a small compiled device tree."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import unittest

spec = importlib.util.spec_from_file_location(
    'audit', Path(__file__).with_name('audit-mi-t1-dt.py'))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


@unittest.skipUnless(shutil.which('dtc'), 'dtc is required')
class T1Tests(unittest.TestCase):
    def tree(self, status='okay', gpio='<&gpio 2 0>'):
        source = """
/dts-v1/;
/ {
    gpio: gpio-controller {
        gpio-controller;
        #gpio-cells = <2>;
    };
    bus {
        status = "%s";
        chip {
            compatible = "mdm,mi_t1_chip";
            gpio-count = <1>;
            first-gpio = <2>;
            mi-t1-gpio-1 = %s;
        };
    };
};
""" % (status, gpio)
        return subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb'],
                              input=source.encode(), capture_output=True, check=True).stdout

    def test_valid(self):
        node = audit.inspect(self.tree())[0]
        self.assertTrue(node['enabled'])
        self.assertEqual(node['gpios']['mi-t1-gpio-1']['arguments'], [2, 0])
        self.assertEqual(node['issues'], [])

    def test_disabled_parent(self):
        self.assertFalse(audit.inspect(self.tree('disabled'))[0]['enabled'])

    def test_invalid_specifier(self):
        self.assertTrue(audit.inspect(self.tree(gpio='<123 2 0>'))[0]['issues'])

    def test_truncated(self):
        with self.assertRaises(ValueError):
            audit.parse_fdt(self.tree()[:39])


if __name__ == '__main__':
    unittest.main()
