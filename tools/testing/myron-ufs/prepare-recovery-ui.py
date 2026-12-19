#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Select minui's native XRGB8888 scanout format in a myron recovery ramdisk."""
import argparse
import os
from pathlib import Path, PurePosixPath
import stat
import tempfile

from ramdisk import encode, need, pack, records, unpack


def select_format(raw):
    entries = list(records(raw))
    for index, (magic, fields, name, data) in enumerate(entries):
        if PurePosixPath(name) != PurePosixPath("prop.default"):
            continue
        need(stat.S_ISREG(fields[1]), "prop.default is not a regular file")
        lines = data.splitlines(keepends=True)
        prefix = b"ro.minui.pixel_format="
        matches = [i for i, line in enumerate(lines) if line.startswith(prefix)]
        need(len(matches) == 1, "expected exactly one recovery ro.minui.pixel_format")
        i, = matches
        value = lines[i].rstrip(b"\r\n")
        need(value[len(prefix):] in (b"RGBX_8888", b"BGRX_8888"),
             "unrecognized recovery pixel format")
        if value == prefix + b"BGRX_8888":
            return raw
        lines[i] = prefix + b"BGRX_8888" + lines[i][len(value):]
        entries[index] = (magic, fields, name, b"".join(lines))
        return encode(entries)
    raise ValueError("missing recovery prop.default")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--input", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--lz4")
    a = p.parse_args()
    need(a.input.resolve() != a.output.resolve(), "output overlaps the input")
    fmt, raw = unpack(a.input, a.lz4)
    result = select_format(raw)
    with tempfile.NamedTemporaryFile(dir=a.output.parent, delete=False) as tmp:
        tmp_path = Path(tmp.name)
    try:
        pack(tmp_path, fmt, result, a.lz4)
        need(unpack(tmp_path, a.lz4) == (fmt, result), "ramdisk readback mismatch")
        os.replace(tmp_path, a.output)
    finally:
        tmp_path.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
