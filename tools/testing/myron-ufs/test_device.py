#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Regression tests for recovery ADB and full-slot snapshot comparisons."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from device import Device, compare, partition
from prepare import PARTS, sha


class DeviceTest(unittest.TestCase):
    def test_recovery_adb(self):
        listing = (b"List of devices attached\nserial recovery product:myron device:myron transport_id:4\n"
                   b"other offline transport_id:5\n")
        with patch.object(Device, "call", side_effect=[listing, b"myron", b"myron", b"myron"]):
            self.assertEqual(Device("adb", "serial").cmd, ["adb", "-s", "serial"])
        with patch.object(Device, "call", return_value=listing.replace(b" recovery ", b" sideload ")):
            with self.assertRaisesRegex(ValueError, "unavailable"):
                Device("adb", "serial")

    def test_measured_slot_size(self):
        d = Device.__new__(Device)
        d.root = ""
        block = "/dev/block/by-name/dtbo_a"
        with patch.object(d, "shell", side_effect=[block, "33554432"]):
            self.assertEqual(partition(d, "dtbo_a"), (block, 32 << 20))
        with patch.object(d, "shell", return_value=""):
            with self.assertRaisesRegex(ValueError, "no block device"):
                partition(d, "dtbo_a")

    def test_padded_partition_is_different(self):
        with tempfile.TemporaryDirectory() as tmp:
            images, candidate = Path(tmp)/"originals", Path(tmp)/"candidate"
            images.mkdir()
            candidate.mkdir()
            ref = b"a" * 4096 + b"AVBf" + bytes(60)
            for part in PARTS:
                (images/(part+".img")).write_bytes(ref)
                (candidate/(part+".img")).write_bytes(bytes(len(ref)))
            originals = {p: sha(images/(p+".img")) for p in PARTS}
            targets = {p: sha(candidate/(p+".img")) for p in PARTS}
            (candidate/"build.json").write_text(json.dumps({"original_sha256": originals, "image_sha256": targets}))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertTrue(compare(images, candidate))
            for tail in (bytes(4096), b"x" + bytes(4095)):
                (images/"dtbo.img").write_bytes(ref + tail)
                output = io.StringIO()
                with contextlib.redirect_stdout(output):
                    self.assertFalse(compare(images, candidate))
                lines = output.getvalue().splitlines()
                self.assertIn("dtbo.img         DIFFERENT", lines)
                self.assertIn(f"  first {len(ref)} bytes: MATCH", lines)
                kind = "contain data" if any(tail) else "all zero"
                self.assertIn(f"  remaining 4096 bytes: {kind}; SHA-256={hashlib.sha256(tail).hexdigest()}", lines)
                self.assertIn("  AVB footer magic at reference end / partition end: AVBf / absent", lines)


if __name__ == "__main__":
    unittest.main()
