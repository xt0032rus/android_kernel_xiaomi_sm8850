#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test the AVB image boundary in a full myron DTBO backup."""
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

from prepare import PARTS, avb_input


class PaddedDtboTest(unittest.TestCase):
    footer = SimpleNamespace(AvbFooter=SimpleNamespace(SIZE=64))

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name)/"dtbo.img"
        self.view = Path(temp.name)/"avb-view"
        with self.path.open("wb") as f:
            f.truncate(32 << 20)

    def put_magic(self, extent):
        with self.path.open("r+b") as f:
            f.seek(extent - 64)
            f.write(b"AVBf")

    def test_embedded_footer_and_zero_tail(self):
        extent = PARTS["dtbo"]
        self.put_magic(extent)
        view = avb_input(self.footer, self.path, "dtbo", self.view)
        self.assertEqual(view.name, self.path.name)
        self.assertEqual(view.stat().st_size, extent)
        with self.path.open("rb") as src:
            self.assertEqual(view.read_bytes(), src.read(extent))
        self.assertEqual(self.path.stat().st_size, 32 << 20)

    def test_footer_at_physical_end(self):
        self.put_magic(32 << 20)
        self.assertEqual(avb_input(self.footer, self.path, "dtbo", self.view), self.path)

    def test_unknown_suffix_rejected(self):
        self.put_magic(PARTS["dtbo"])
        with self.path.open("r+b") as f:
            f.seek(-1, 2)
            f.write(b"x")
        with self.assertRaisesRegex(ValueError, "data follows"):
            avb_input(self.footer, self.path, "dtbo", self.view)
        self.assertFalse(self.view.exists())

    def test_missing_footer_rejected(self):
        with self.assertRaisesRegex(ValueError, "missing AVB footer"):
            avb_input(self.footer, self.path, "dtbo", self.view)


if __name__ == "__main__":
    unittest.main()
