#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the debug kernel's initramfs from the paired, unpacked recovery images."""
import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import stat
import tempfile

from ramdisk import ENTRY_MARKER, MARKER, need, records, unpack


RECOVERY_PROGRAMS = frozenset({"system/bin/init", "system/bin/recovery", "system/bin/adbd"})


def checked_archive(path, digest, lz4, required, trusted_probe=False):
    with path.open("rb") as src:
        actual = hashlib.sha256(src.read()).hexdigest()
    if digest is not None:
        need(actual == digest, f"{path.name}: ramdisk SHA-256 mismatch")
    _, raw = unpack(path, lz4)
    found = set()
    for _, fields, name, data in records(raw):
        name = str(PurePosixPath(name))
        need(name not in (MARKER, ENTRY_MARKER), f"unexpected boot control file: {name}")
        need(trusted_probe or name != "myron-recovery-init", "conflicting PID 1")
        if name in ("system", "system/bin"):
            need(stat.S_ISDIR(fields[1]), f"{path.name}: /{name} must be a directory")
        if name in RECOVERY_PROGRAMS:
            need(name in required, f"{path.name}: would replace recovery's /{name}")
        if name in required:
            need(stat.S_ISREG(fields[1]) and fields[1] & 0o111 and
                 data[:6] == b"\x7fELF\x02\x01" and data[18:20] == b"\xb7\x00",
                 f"expected executable arm64 ELF at /{name}")
            found.add(name)
    need(found == required, f"{path.name}: missing {sorted(required - found)}")
    # The kernel's newc decoder starts each member on a four-byte boundary.
    return raw + bytes(-len(raw) % 4)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("probe", "recovery", "vendor", "output"):
        p.add_argument("--" + name, required=True, type=Path)
    for name in ("recovery", "vendor"):
        p.add_argument(f"--{name}-sha256", required=True)
    p.add_argument("--lz4")
    a = p.parse_args()
    sources = (a.probe, a.recovery, a.vendor)
    need(a.output.resolve() not in {s.resolve() for s in sources}, "output overlaps an input")
    members = [
        checked_archive(a.recovery, a.recovery_sha256, a.lz4, RECOVERY_PROGRAMS),
        checked_archive(a.vendor, a.vendor_sha256, a.lz4, set()),
        checked_archive(a.probe, None, a.lz4, {"myron-recovery-init"}, True),
    ]
    # Keep each TRAILER!!! so hard links do not cross archive boundaries.
    with tempfile.NamedTemporaryFile(dir=a.output.parent, delete=False) as tmp:
        tmp_path = Path(tmp.name)
    try:
        with tmp_path.open("wb") as out:
            for member in members:
                out.write(member)
        os.replace(tmp_path, a.output)
    finally:
        tmp_path.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
