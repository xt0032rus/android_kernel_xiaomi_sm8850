#!/usr/bin/env python3
"""Check recovery output with a two-digit descriptor without flashing."""
import os
from pathlib import Path
import subprocess
import unittest


class RecoveryUiTest(unittest.TestCase):
    def test_two_digit_descriptor(self):
        for name in ('recovery-update-binary.sh', 'recovery-restore-binary.sh'):
            with self.subTest(name=name):
                lines = Path(__file__).with_name(name).read_text().splitlines()
                ui = next(line for line in lines if line.startswith('ui()'))
                read_fd, write_fd = os.pipe()
                os.dup2(write_fd, 24)
                try:
                    result = subprocess.run(['/bin/sh', '-c', 'outfd=24; ' + ui + '; ui "test message"'],
                                            pass_fds=(24,), capture_output=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(os.read(read_fd, 1024), b'ui_print test message\nui_print\n')
                finally:
                    os.close(24)
                    os.close(write_fd)
                    os.close(read_fd)


if __name__ == '__main__':
    unittest.main()
