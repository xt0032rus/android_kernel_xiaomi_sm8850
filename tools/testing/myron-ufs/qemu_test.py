#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Boot the kernel and early ramdisks extracted from a prepared myron image set."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import selectors
import struct
import subprocess
import tempfile
import time
import uuid
import zlib

from evidence import RECORD, excerpt
from prepare import HERE, sha, unpack_args, vendor_layout
from ramdisk import need


def make_lun(path, primary, backup):
    # QEMU UFS exports 4 KiB logical blocks. Use a primary and a backup GPT.
    sector, blocks, first, last = 4096, 8192, 256, 7935
    disk = bytearray(sector * blocks)
    disk[446:462] = struct.pack("<B3sB3sII", 0, b"\0\x02\0", 0xee, b"\xff"*3, 1, blocks-1)
    disk[510:512] = b"\x55\xaa"
    entries = bytearray(128 * 128)
    entries[:128] = struct.pack("<16s16sQQQ72s", uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le,
                                uuid.UUID(int=42).bytes_le, first, last, 0, "super".encode("utf-16le"))
    backup_entries = blocks - 1 - len(entries)//sector
    for lba, alt, array in [(1, blocks-1, 2), (blocks-1, 1, backup_entries)]:
        header = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0,
                                       lba, alt, 34, blocks-34, uuid.UUID(int=14).bytes_le,
                                       array, 128, 128, zlib.crc32(entries)))
        struct.pack_into("<I", header, 16, zlib.crc32(header))
        disk[lba*sector:lba*sector+len(header)] = header
        disk[array*sector:array*sector+len(entries)] = entries
    for offset, valid in [(4096, primary), (8192, backup)]:
        geom = bytearray(struct.pack("<II32sIII", 0x616c4467, 52, bytes(32), 65536, 2, sector))
        geom[8:40] = hashlib.sha256(geom).digest()
        if not valid:
            geom[8] ^= 1
        start = first*sector + offset
        disk[start:start+len(geom)] = geom
    path.write_bytes(disk)
    return hashlib.sha256(disk[first*sector:first*sector+65536]).hexdigest()


def boot(cmd):
    log = bytearray()
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            deadline = time.monotonic() + 120
            with selectors.DefaultSelector() as selector:
                selector.register(proc.stdout, selectors.EVENT_READ)
                while time.monotonic() < deadline:
                    if not selector.select(1):
                        continue
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    log.extend(chunk)
                    if any(b" target=qemu result=" in s for s in log[-16384:].split(b"\n")[:-1]):
                        break
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    proc.kill()
    return bytes(log)


def run_case(case, work, out, kernel, initrd, a):
    name, primary, backup = case
    disk = work/(name+".raw")
    digest = make_lun(disk, primary, backup)
    before = sha(disk)
    flags = "console=ttyAMA0 earlycon=pl011,0x09000000 nokaslr panic=-1 rdinit=/init"
    if name == "identity":
        flags += " iommu.passthrough=1"
    cmd = [a.qemu, "-machine", "virt,gic-version=3,iommu=smmuv3", "-cpu", "max", "-smp", "2",
           "-m", "1024", "-nographic", "-monitor", "none", "-no-reboot", "-nic", "none",
           "-kernel", str(kernel), "-initrd", str(initrd), "-append", flags, "-device", "ufs,id=ufs0",
           "-blockdev", json.dumps({"driver": "raw", "node-name": "lu", "read-only": True,
                                    "file": {"driver": "file", "filename": str(disk), "read-only": True}}),
           "-device", "ufs-lu,bus=ufs0,drive=lu,lun=0"]
    if a.qemu_data:
        cmd += ["-L", str(a.qemu_data)]
    raw = boot(cmd)
    text = excerpt(raw)
    (out/(name+".txt")).write_text(text)
    rows = [dict(s.split("=", 1) for s in m[3].split()) for m in RECORD.finditer(text) if m[2] == "qemu"]
    need(rows and rows[0].get("stage") == "START" and sha(disk) == before, f"{name}: boot or media check failed")
    if name == "identity":
        need(rows[-1].get("reason") == "DOMAIN" and rows[-1].get("result") == "FAIL"
             and not any(r.get("stage") == "READ" for r in rows), "untranslated domain was accepted")
    else:
        read = next((r for r in rows if r.get("stage") == "READ"), {})
        need(read.get("sha256") == digest and read.get("bytes") == "65536"
             and read.get("geometry") == f"{int(primary)},{int(backup)}", f"{name}: wrong super data")
        expect = "QEMU_PASS" if primary or backup else "FAIL"
        need(rows[-1].get("result") == expect and
             (expect != "FAIL" or rows[-1].get("reason") == "READ_OR_GEOMETRY"), f"{name}: wrong verdict")
    need("result=PHONE_PASS" not in text, "virtual boot must never produce phone evidence")
    print(name, rows[-1], "read-only disk verified", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--candidate", required=True, type=Path)
    p.add_argument("--tools", type=Path, default=HERE/"tools")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--qemu", default="qemu-system-aarch64")
    p.add_argument("--qemu-data", type=Path)
    p.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    a = p.parse_args()
    report = json.loads((a.candidate/"build.json").read_text())
    for part in ("boot", "vendor_boot", "dtbo", "recovery"):
        need(sha(a.candidate/(part+".img")) == report["image_sha256"][part], f"{part}: hash mismatch")
    a.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(dir=a.out) as tmp:
        work = Path(tmp).resolve()
        for part in ("boot", "vendor_boot", "recovery"):
            unpack_args(a.tools/"mkbootimg", a.candidate/(part+".img"), work/part)
        layout = vendor_layout(a.candidate/"vendor_boot.img")
        # This fixture has a single unconditional PLATFORM vendor ramdisk.
        need(len(layout) == 1 and layout[0][0] == 1 and not any(layout[0][2]), "unsupported vendor ramdisk selection")
        ramdisk = work/"combined-initrd"
        ramdisk.write_bytes((work/"vendor_boot/vendor_ramdisk00").read_bytes() +
                            (work/"recovery/ramdisk").read_bytes())
        cases = [("valid", True, True), ("backup-only", False, True), ("corrupt", False, False),
                 ("identity", True, True)]
        with ThreadPoolExecutor(a.jobs) as pool:
            futures = [pool.submit(run_case, case, work, a.out, work/"boot/kernel", ramdisk, a) for case in cases]
            for future in futures:
                future.result()


if __name__ == "__main__":
    main()
