#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read myron slot images or collect UFS evidence over an existing ADB connection."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from contextlib import contextmanager

from evidence import EARLY, UUID, analyze, excerpt
from prepare import PARTS, sha
from ramdisk import need


@contextmanager
def activity(message, detail=None):
    print(message, file=sys.stderr, flush=True)
    start = time.monotonic()
    done = threading.Event()

    def report():
        while not done.wait(5):
            suffix = ", " + detail() if detail else ""
            print(f"  {message} ({int(time.monotonic() - start)} s{suffix})",
                  file=sys.stderr, flush=True)

    reporter = threading.Thread(target=report, daemon=True)
    reporter.start()
    try:
        yield
    finally:
        done.set()
        reporter.join()


class Device:
    def __init__(self, adb, serial):
        self.cmd = [adb]
        with activity(f"Listing ADB devices using {shutil.which(adb) or adb}"):
            lines = self.call(["devices", "-l"]).decode(errors="replace").splitlines()
        rows = [line.split() for line in lines if line.strip() and
                not line.startswith(("List of devices", "*"))]
        states = {r[0]: r[1] for r in rows if len(r) >= 2}
        available = [s for s, state in states.items() if state in ("device", "recovery")]
        listing = ", ".join(f"{s} ({state})" for s, state in states.items()) or "none"
        if serial:
            need(serial in available, f"{serial} is unavailable for shell access; ADB lists: {listing}")
        else:
            need(available, f"no ADB shell device in device or recovery state; ADB lists: {listing}")
            need(len(available) == 1, f"multiple ADB shell devices; select myron with --serial; ADB lists: {listing}")
            serial = available[0]
        self.cmd += ["-s", serial]
        self.root = ""
        with activity(f"Checking product on {serial} ({states[serial]})"):
            products = [self.shell("getprop " + prop) for prop in
                        ("ro.product.device", "ro.build.product", "ro.product.vendor.device")]
        need("myron" in products and not ({"nezha", "annibale"} & set(products)),
             f"device does not identify as myron: {products}")

    def call(self, args, timeout=35):
        p = subprocess.run([*self.cmd, *args], capture_output=True, timeout=timeout)
        if p.returncode:
            raise ValueError(p.stderr.decode(errors="replace").strip() or f"ADB command failed ({p.returncode})")
        return p.stdout

    def shell(self, cmd, timeout=35):
        return self.call(["shell", "-T", cmd], timeout).decode(errors="replace").strip()

    def privilege(self):
        with activity("Checking ADB shell UID"):
            if self.shell("id -u") == "0":
                return True
        try:
            with activity("Requesting root via su; check the phone for a prompt (25 s timeout)"):
                if self.shell("su -c 'id -u'", 25) == "0":
                    self.root = "su"
                    return True
        except (ValueError, subprocess.TimeoutExpired):
            pass
        return False

    def as_root(self, cmd):
        return ("su -c " + shlex.quote(cmd)) if self.root else cmd

    def metadata(self):
        props = ("ro.product.device", "ro.boot.slot_suffix", "ro.build.fingerprint",
                 "ro.bootmode", "ro.boot.bootreason", "ro.boot.verifiedbootstate",
                 "ro.boot.vbmeta.device_state")
        with activity("Reading boot properties and current slot"):
            meta = {k: self.shell("getprop " + k) for k in props}
            meta["release"] = self.shell("uname -r")
            meta["boot_id"] = self.shell("cat /proc/sys/kernel/random/boot_id")
        return meta


def describe_larger_partition(image, reference_size, actual_size, reference_hash):
    """Report what differs without treating a matching prefix as a full match."""
    prefix, tail = hashlib.sha256(), hashlib.sha256()
    zeros = True
    with image.open("rb") as f:
        left = reference_size
        while left:
            chunk = f.read(min(left, 1 << 20))
            need(chunk, f"{image.name}: backup ended before the reference boundary")
            prefix.update(chunk)
            left -= len(chunk)
        for chunk in iter(lambda: f.read(1 << 20), b""):
            tail.update(chunk)
            if zeros and chunk.count(0) != len(chunk):
                zeros = False
        need(f.tell() == actual_size, f"{image.name}: backup size changed during comparison")
        markers = []
        for size in (reference_size, actual_size):
            if size >= 64:
                f.seek(size - 64)
                markers.append("AVBf" if f.read(4) == b"AVBf" else "absent")
    print(f"  first {reference_size} bytes: {'MATCH' if prefix.hexdigest() == reference_hash else 'DIFFERENT'}")
    print(f"  remaining {actual_size - reference_size} bytes: {'all zero' if zeros else 'contain data'}; "
          f"SHA-256={tail.hexdigest()}")
    if len(markers) == 2:
        print(f"  AVB footer magic at reference end / partition end: {' / '.join(markers)}", flush=True)


def compare(images, candidate):
    report = json.loads((candidate/"build.json").read_text())
    mismatched = []
    for part in PARTS:
        name = part + ".img"
        original = images/name
        reference_size = (candidate/name).stat().st_size
        actual_size = original.stat().st_size
        with activity(f"Comparing {name} SHA-256"):
            need(sha(candidate/name) == report["image_sha256"][part], f"damaged candidate: {name}")
            reference_hash = report["original_sha256"][part]
            matched = actual_size == reference_size and sha(original) == reference_hash
        print(f"{name:16} " + ("MATCH" if matched else "DIFFERENT"), flush=True)
        if actual_size != reference_size:
            print(f"  backup: {actual_size} bytes; candidate: {reference_size} bytes", flush=True)
            if actual_size > reference_size:
                describe_larger_partition(original, reference_size, actual_size, reference_hash)
        if not matched:
            mismatched.append(name)
    return not mismatched


def partition(d, name):
    paths = [f"/dev/block/by-name/{name}", f"/dev/block/bootdevice/by-name/{name}"]
    find = f"""for p in {' '.join(paths)}; do
        if [ -b "$p" ]; then echo "$p"; exit 0; fi
    done
    for u in /sys/class/block/*/uevent; do
        grep -Fxq 'PARTNAME={name}' "$u" 2>/dev/null || continue
        dir=${{u%/uevent}}
        p=/dev/block/${{dir##*/}}
        if [ -b "$p" ]; then echo "$p"; fi
    done"""
    nodes = d.shell(d.as_root(find)).splitlines()
    need(nodes, f"{name}: no block device with this slot partition name")
    need(len(nodes) == 1, f"{name}: ambiguous block devices: {nodes}")
    block = nodes[0]
    need(block in paths or re.fullmatch(r"/dev/block/[a-zA-Z0-9][a-zA-Z0-9_.-]*", block),
         f"{name}: unexpected block device path: {block}")
    raw = d.shell(d.as_root("blockdev --getsize64 " + shlex.quote(block)))
    need(re.fullmatch(r"[0-9]+", raw) and int(raw) > 0 and int(raw) % 512 == 0,
         f"{name}: invalid byte count from blockdev at {block}: {raw!r}")
    return block, int(raw)


def snapshot(d, a):
    need(d.privilege(), "root access is required to read the four slot partitions")
    meta = d.metadata()
    suffix = meta["ro.boot.slot_suffix"]
    need(suffix in ("_a", "_b"), "could not identify the running A/B slot")
    need(re.fullmatch(UUID, meta["boot_id"]), "could not identify the running boot")
    out = a.out.resolve()
    need(not out.exists(), "snapshot destination already exists")
    layout = {}
    for part in PARTS:
        name = part + suffix
        with activity(f"Locating {name}"):
            block, size = partition(d, name)
        layout[part] = (block, size)
        print(f"  {name}: {block}, {size} bytes", flush=True)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".myron-snapshot-", dir=out.parent) as tmp:
        dest = Path(tmp)/"images"
        dest.mkdir(mode=0o700)
        hashes = {}
        for part, (block, size) in layout.items():
            name = part + suffix
            image = dest/(part+".img")
            with image.open("xb") as f:
                read = d.as_root(f"dd if={block} bs=1048576 2>/dev/null")
                with activity(f"Reading {name} ({size >> 20} MiB)",
                              lambda: f"{os.fstat(f.fileno()).st_size >> 20} MiB received"):
                    proc = subprocess.run([*d.cmd, "exec-out", read], stdout=f, stderr=subprocess.PIPE, timeout=240)
            need(proc.returncode == 0 and image.stat().st_size == size, f"{name}: incomplete read")
            image.chmod(0o600)
            with activity(f"Verifying {name} SHA-256 on phone and computer"):
                hashes[part] = sha(image)
                remote = d.shell(d.as_root("sha256sum " + block), 150).split()
            need(remote and remote[0] == hashes[part], f"{name}: readback checksum differs")
        need(d.shell("getprop ro.boot.slot_suffix") == suffix and
             d.shell("cat /proc/sys/kernel/random/boot_id") == meta["boot_id"], "device rebooted during snapshot")
        sizes = {part: size for part, (_, size) in layout.items()}
        (dest/"inputs.json").write_text(json.dumps({**meta, "sha256": hashes, "partition_bytes": sizes},
                                                  indent=2) + "\n")
        dest.rename(out)
    print(f"Saved verified originals for slot {suffix[1:]} to {out}")
    if a.candidate:
        need(compare(out, a.candidate), "candidate differs; keep the verified originals and use this layout report before flashing")


def collect(d, out):
    meta = d.metadata()
    meta["root_available"] = d.privilege()
    errors, sources = {}, {}
    try:
        with activity("Listing pstore records"):
            names = d.shell(d.as_root("ls -1 /sys/fs/pstore")).splitlines()
    except (ValueError, subprocess.TimeoutExpired) as e:
        names = []
        errors["pstore"] = str(e)
    cmds = {"dmesg": "dmesg"}
    for name in names:
        if re.fullmatch(r"(?:console|pmsg|dmesg)-ramoops-[0-9]+", name):
            cmds[name] = "cat /sys/fs/pstore/" + name
    for name, cmd in cmds.items():
        try:
            with activity(f"Collecting {name}"):
                raw = d.call(["shell", "-T", d.as_root(cmd)])
            sources[name] = excerpt(raw, pmsg=name.startswith("pmsg-"))
        except (ValueError, subprocess.TimeoutExpired) as e:
            errors[name] = str(e)
    if not (set(cmds) - {"dmesg"}):
        errors.setdefault("pstore", "no readable ramoops files listed")
    report = {"device": meta, "read_errors": errors, "boots": analyze(sources, meta["boot_id"]),
              "early_failures_without_boot_id": {n: EARLY.findall(t) for n, t in sources.items() if EARLY.search(t)}}
    # Publish only a complete archive and only create a previously unused filename.
    out = out.resolve()
    need(not out.exists(), "log destination already exists")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        z = Path(tmp)/"logs.zip"
        with zipfile.ZipFile(z, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("report.json", json.dumps(report, indent=2) + "\n")
            for name, content in sources.items():
                archive.writestr(name + ".txt", content)
        os.link(z, out)
    for row in report["boots"]:
        print(row["boot_id"], row["status"], "(live)" if row["current_boot"] else "(previous boot)")
    if not report["boots"]:
        print("NO_PROBE_RECORDS")
    print(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="command", required=True)
    check = sub.add_parser("check", help="compare four local originals with a test image set")
    check.add_argument("--images", required=True, type=Path)
    check.add_argument("--candidate", required=True, type=Path)
    snap = sub.add_parser("snapshot", help="back up and hash four partitions of the running slot")
    snap.add_argument("--out", required=True, type=Path)
    snap.add_argument("--candidate", type=Path)
    log = sub.add_parser("collect", help="collect filtered kernel and ramoops records")
    log.add_argument("--out", required=True, type=Path)
    for s in (snap, log):
        s.add_argument("--adb", default="adb")
        s.add_argument("--serial")
    a = p.parse_args()
    if a.command == "check":
        need(compare(a.images, a.candidate), "base differs; prepare from the matching originals")
    else:
        device = Device(a.adb, a.serial)
        if a.command == "snapshot":
            snapshot(device, a)
        else:
            collect(device, a.out)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, KeyError, subprocess.TimeoutExpired) as e:
        sys.exit(f"device: {e}")
