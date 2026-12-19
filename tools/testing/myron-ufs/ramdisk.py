# SPDX-License-Identifier: GPL-2.0-only
"""Edit Android newc ramdisks without following archive paths or symlinks."""
import gzip
from pathlib import Path, PurePosixPath
import shutil
import stat
import subprocess


def need(condition, message):
    if not condition:
        raise ValueError(message)


def records(data):
    pos = 0
    seen = set()
    while True:
        magic = data[pos:pos + 6]
        need(magic in (b"070701", b"070702"), "unsupported or truncated newc header")
        fields = [int(data[pos + n:pos + n + 8], 16) for n in range(6, 110, 8)]
        pos += 110
        size, namesize = fields[6], fields[11]
        need(namesize and pos + namesize <= len(data), "bad newc name length")
        raw = data[pos:pos + namesize]
        need(raw[-1:] == b"\0" and b"\0" not in raw[:-1], "bad newc name")
        name = raw[:-1].decode("utf-8")
        key = PurePosixPath(name)
        need(not key.is_absolute() and ".." not in key.parts and key not in seen,
             f"unsafe or duplicate newc entry {name!r}")
        seen.add(key)
        pos = (pos + namesize + 3) & ~3
        need(pos + size <= len(data), f"truncated newc data for {name}")
        blob = data[pos:pos + size]
        pos = (pos + size + 3) & ~3
        if magic == b"070702":
            need(sum(blob) & 0xffffffff == fields[12], "newc checksum mismatch")
        yield magic, fields, name, blob
        if name == "TRAILER!!!":
            need(not data[pos:].strip(b"\0"), "unexpected second archive or trailing data")
            return


def encode(entries):
    out = bytearray()
    for magic, fields, name, blob in entries:
        fields = fields.copy()
        name = name.encode() + b"\0"
        fields[6], fields[11] = len(blob), len(name)
        fields[12] = sum(blob) & 0xffffffff if magic == b"070702" else 0
        out += magic + b"".join(f"{v:08x}".encode() for v in fields) + name
        out += b"\0" * (-len(out) % 4)
        out += blob
        out += b"\0" * (-len(out) % 4)
    out += b"\0" * (-len(out) % 512)
    return bytes(out)


MARKER = "myron-ufs-return-to-bootloader"
ENTRY_MARKER = "myron-ufs-entry-control"


def rewrite(raw, probe=None, *, marker=None):
    need(marker in (None, MARKER, ENTRY_MARKER), "unknown diagnostic marker")
    need(not marker or probe is not None, "diagnostic marker requires a recovery probe")
    result = []
    stripped = 0
    init_found = False
    executables = set()
    mountpoints = set()
    for magic, fields, name, blob in records(raw):
        path = PurePosixPath(name)
        if str(path) in (MARKER, ENTRY_MARKER):
            raise ValueError(f"input ramdisk already contains /{path}")
        if probe is not None and str(path) == "init":
            need(stat.S_ISLNK(fields[1]) and blob == b"/system/bin/init",
                 "unexpected recovery /init; need the dedicated Evolution X ramdisk")
            fields[1], fields[4], blob = stat.S_IFREG | 0o755, 1, probe
            init_found = True
        if str(path) in ("dev", "proc", "sys") and stat.S_ISDIR(fields[1]):
            mountpoints.add(str(path))
        if str(path) in ("system/bin/init", "system/bin/recovery") and stat.S_ISREG(fields[1]):
            if fields[1] & 0o111 and blob.startswith(b"\x7fELF"):
                executables.add(str(path))
        in_modules = any(
            a == "lib" and b == "modules" for a, b in zip(path.parts, path.parts[1:]))
        if in_modules and not stat.S_ISDIR(fields[1]):
            if path.name.endswith((".ko", ".ko.gz", ".ko.xz", ".ko.zst")):
                stripped += 1
                continue
            if path.name.startswith("modules."):
                if path.name.endswith(".bin") or not stat.S_ISREG(fields[1]):
                    continue
                blob = b""
        elif path.name.endswith((".ko", ".ko.gz", ".ko.xz", ".ko.zst")):
            raise ValueError(f"unexpected kernel module outside lib/modules: {path}")
        result.append((magic, fields, name, blob))
    if probe is not None:
        need(init_found and len(executables) == 2 and len(mountpoints) == 3,
             "missing recovery init, recovery executable or early mountpoint")
    if marker:
        # The trailer is the last newc record. Use a fresh inode for the marker.
        inode = 1 + max(entry[1][0] for entry in result)
        need(inode <= 0xffffffff, "no inode available for the return marker")
        fields = [inode, stat.S_IFREG | 0o644, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0]
        result.insert(-1, (result[-1][0], fields, marker, b""))
    return encode(result), stripped


def unpack(path, lz4):
    data = Path(path).read_bytes()
    if data.startswith(b'\x1f\x8b'):
        return "gzip", gzip.decompress(data)
    variants = {b"\x02\x21\x4c\x18": "legacy", b"\x04\x22\x4d\x18": "frame"}
    if data[:4] in variants:
        tool = lz4 or shutil.which("lz4")
        need(tool, "install lz4 to process this ramdisk")
        return variants[data[:4]], subprocess.run(
            [str(tool), "-dqc", str(path)], check=True, stdout=subprocess.PIPE).stdout
    need(data[:6] in (b"070701", b"070702"), "unsupported ramdisk compression")
    return "raw", data


def pack(path, fmt, raw, lz4):
    if fmt in ("legacy", "frame"):
        args = [str(lz4 or shutil.which("lz4")), "-9", "-q", "-c"]
        if fmt == "legacy":
            args += ["-l"]
        with open(path, "wb") as out:
            subprocess.run(args, input=raw, stdout=out, check=True)
    else:
        Path(path).write_bytes(gzip.compress(raw, compresslevel=9, mtime=0) if fmt == "gzip" else raw)
