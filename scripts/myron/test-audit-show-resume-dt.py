#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import struct
import unittest

spec = importlib.util.spec_from_file_location('audit', Path(__file__).with_name('audit-show-resume-dt.py'))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


def cells(*values):
    return struct.pack('>' + 'I' * len(values), *values)


class ResumeMappingTest(unittest.TestCase):
    def setUp(self):
        self.nodes = {
            '/': {},
            '/soc': {'#address-cells': cells(2), '#size-cells': cells(2)},
            '/soc/show': {'compatible': b'qcom,show-resume-irqs\0', 'reg': cells(0, 0x17000000, 0, 0x10000)},
            '/soc/gic': {'compatible': b'arm,gic-v3\0', 'reg': cells(0, 0x17000000, 0, 0x10000)},
        }

    def test_match(self):
        self.assertEqual(audit.inspect(self.nodes)['gic'], '/soc/gic')

    def test_different_address(self):
        self.nodes['/soc/show']['reg'] = cells(0, 0x18000000, 0, 0x10000)
        with self.assertRaises(ValueError):
            audit.inspect(self.nodes)

    def test_small_region(self):
        self.nodes['/soc/show']['reg'] = cells(0, 0x17000000, 0, 0x100)
        with self.assertRaises(ValueError):
            audit.inspect(self.nodes)

    def test_disabled_gic(self):
        self.nodes['/soc/gic']['status'] = b'disabled\0'
        with self.assertRaises(ValueError):
            audit.inspect(self.nodes)


if __name__ == '__main__':
    unittest.main()
