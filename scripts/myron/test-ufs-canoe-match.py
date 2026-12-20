#!/usr/bin/env python3
"""Exercise the UFS board matcher with the shipping DT and other machines."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / 'drivers/ufs/host/ufs-qcom.c'


class CanoeMatchTest(unittest.TestCase):
    def test_matcher(self):
        source = SOURCE.read_text()
        start = source.index('static bool ufs_qcom_is_canoe(')
        end = source.index('\n}', start) + 2
        helper = source[start:end]
        harness = r'''
#include <stdbool.h>
#include <string.h>
#include <assert.h>
struct device { const char *of_node; };
static const char *machine;
static bool of_device_is_compatible(const char *node, const char *value)
{ return node && !strcmp(node, value); }
static bool of_machine_is_compatible(const char *value)
{ return machine && !strcmp(machine, value); }
''' + helper + r'''
int main(void)
{
    struct device generic = { "qcom,ufshc" };
    struct device canoe = { "qcom,canoe-ufshc" };
    struct device other = { "qcom,sm8550-ufshc" };
    machine = "qcom,canoe";
    assert(ufs_qcom_is_canoe(&generic));
    assert(!ufs_qcom_is_canoe(&other));
    machine = "qcom,other";
    assert(!ufs_qcom_is_canoe(&generic));
    assert(ufs_qcom_is_canoe(&canoe));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'test.c'
            binary = Path(tmp) / 'test'
            src.write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', str(src), '-o', str(binary)],
                           check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
