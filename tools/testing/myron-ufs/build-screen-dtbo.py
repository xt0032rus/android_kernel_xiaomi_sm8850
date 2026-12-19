#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a single-entry Android DTBO table from the paired myron UFS test inputs."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

BASE_SHA = "d9143bbc07ff12f0ed730a262e3255a997ea41d580cba868419f049c8dd1c4e3"
TABLE_SHA = "681c40a64614b2399f8b73a08456c36fc165432e94bc3efff6f8660e9cb546d3"
SOURCE = Path(__file__).with_name("myron-ufs-screen.dtso")
SCREEN = "framebuffer@fc800000"
PANEL_SUPPLIES = {"vdd": 11, "vddio": 12, "vci": 13}


def checked_input(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Unexpected source SHA-256 for {path}")
    return data


def command(*args):
    return subprocess.run(list(map(str, args)), check=True, stdout=subprocess.PIPE).stdout


def strings(blob, path, prop):
    return command("fdtget", "-t", "s", blob, path, prop).decode().strip().split()


def get_bytes(blob, path, name):
    raw = command("fdtget", "-t", "bx", blob, path, name)
    return bytes(int(v, 16) for v in raw.split())


def properties(blob, path):
    names = command("fdtget", "-p", blob, path).decode().splitlines()
    return {n: get_bytes(blob, path, n) for n in names}


def copy_node(blob, source, out, dest):
    command("fdtput", "-c", out, dest)
    for name, data in properties(blob, source).items():
        command("fdtput", "-t", "bx", out, dest, name, *(f"{v:02x}" for v in data))


def build(base_image, table_image, work, firmware_panel=False):
    base = checked_input(base_image, BASE_SHA)
    table = checked_input(table_image, TABLE_SHA)
    magic, total, hdr, stride, count, off, page, version = struct.unpack_from(">8I", table)
    if (magic, hdr, stride, count, off, page, version) != (0xd7b7ab1e, 32, 32, 1, 32, 4096, 0):
        raise ValueError("Expected the single-entry myron Android DTBO table")
    length, start = struct.unpack_from(">II", table, off)
    if start != off + stride or total != start + length or any(table[total:]):
        raise ValueError("Unexpected DT table layout")
    board = work / "board.dtbo"
    board.write_bytes(table[start:total])
    # Build an ordinary DT overlay that can also be applied after the original
    # board overlay for an independent reference during merge verification.
    diagnostic = work / "screen.dtbo"
    command("dtc", "-Wno-avoid_unnecessary_addr_size", "-@", "-I", "dts", "-O", "dtb",
            "-o", diagnostic, SOURCE)
    chosen = "/fragment@0"
    source = chosen + "/__overlay__"
    # Fold this second overlay into the original entry; ABL selects one board
    # overlay. Keep every board selector, numeric phandle and existing fixup.
    dest = "/fragment@304"
    nested = dest + "/__overlay__"
    result = work / "screen-board.dtbo"
    result.write_bytes(board.read_bytes())
    for src, dst in ((chosen, dest), (source, nested), (source+"/"+SCREEN, nested+"/"+SCREEN)):
        copy_node(diagnostic, src, result, dst)
    splash, = strings(result, "/__symbols__", "splash_memory")
    pool = properties(result, splash)
    if (pool["label"] != b"cont_splash_region\0" or
            pool["reg"] != struct.pack(">4I", 0, 0xfc800000, 0, 0x02b00000) or
            "reusable" in pool):
        raise ValueError("Unexpected splash pool")
    if properties(diagnostic,"/fragment@1/__overlay__") != {"no-map": b""}:
        raise ValueError("Unexpected splash overlay")
    command("fdtput", result, splash, "no-map")
    fix, = strings(diagnostic, "/__fixups__", "mdss_mdp")
    if fix != source + "/" + SCREEN + ":display:0":
        raise ValueError("Unexpected display phandle fixup")
    old = strings(result, "/__fixups__", "mdss_mdp")
    command("fdtput", "-t", "s", result, "/__fixups__", "mdss_mdp", *old, dest+fix[len(chosen):])

    if firmware_panel:
        panel = work / "panel.dtbo"
        command("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", panel,
                SOURCE.with_name("myron-ufs-panel-firmware.dtso"))
        fragment = "/fragment@305"
        overlay = fragment + "/__overlay__"
        copy_node(panel, fragment, result, fragment)
        copy_node(panel, overlay, result, overlay)
        for number in PANEL_SUPPLIES.values():
            path = f"{overlay}/rpmh-regulator-l{number}b-e0"
            copy_node(panel, path, result, path)

    new_overlay = result.read_bytes()
    out = bytearray(table[:start]) + new_overlay
    struct.pack_into(">I", out, 4, len(out))
    struct.pack_into(">I", out, off, len(new_overlay))
    out.extend(b"\0" * (-len(out) % page))
    return base, board, diagnostic, result, out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True, type=Path, help="released payload/dtb.img")
    parser.add_argument("--table", required=True, type=Path, help="released payload/dtbo.img")
    parser.add_argument("--out", required=True, type=Path, help="new raw Android DT table")
    parser.add_argument("--firmware-panel", action="store_true",
                        help="reserve the three dedicated DSI supplies for firmware during the UFS screen test")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        base, board, screen, result, table = build(args.base, args.table, work, args.firmware_panel)
        for index in range(8):
            if len(base) < 40 or struct.unpack_from(">I",base)[0] != 0xd00dfeed:
                raise ValueError("Invalid concatenated base DTB")
            length = struct.unpack_from(">I",base,4)[0]
            if length < 40 or length > len(base):
                raise ValueError("Invalid base DTB size")
            b = work/f"base{index}.dtb"
            b.write_bytes(base[:length])
            base = base[length:]
            orig = work/"original.dtb"
            ref = work/"reference.dtb"
            merged = work/"merged.dtb"
            command("fdtoverlay","-i",b,"-o",orig,board)
            # These existing properties would change the interpretation or
            # overwrite a bootloader console description if present.
            if command("fdtget","-l",orig,"/chosen").strip():
                raise ValueError("An existing chosen subnode requires review")
            if set(properties(orig,"/chosen")) & {"ranges", "#address-cells", "#size-cells"}:
                raise ValueError("An existing chosen address layout requires review")
            overlays = [screen]
            if args.firmware_panel:
                # Check the electrical identity on every base before deferring ownership.
                for supply, number in PANEL_SUPPLIES.items():
                    rail = f"/soc/rsc@18900000/rpmh-regulator-l{number}b-e0"
                    regulator = rail + f"/regulator-pmh0101-l{number}"
                    phandle = get_bytes(orig, regulator, "phandle")
                    if (strings(orig, rail, "qcom,resource-name") != [f"L{number}B_E0"] or
                            get_bytes(orig, rail, "proxy-supply") != phandle or
                            get_bytes(orig, "/soc/qcom,dsi-display-primary", supply + "-supply") != phandle):
                        raise ValueError(f"Unexpected panel {supply} supply in base {index}")
                overlays.append(work / "panel.dtbo")
            command("fdtoverlay","-i",orig,"-o",ref,*overlays)
            command("fdtoverlay","-i",b,"-o",merged,result)
            canonical = lambda path: command("dtc","-q","-q","-s","-I","dtb","-O","dts",path)
            if canonical(merged) != canonical(ref):
                raise ValueError(f"Board overlay differs from reference merge for base DTB {index}")
            child = properties(merged,"/chosen/"+SCREEN)
            parent = properties(merged,"/chosen")
            cells = struct.pack(">I", 2)
            if parent["ranges"] or parent["#address-cells"] != cells or parent["#size-cells"] != cells:
                raise ValueError("Framebuffer requires an identity-mapped 64-bit chosen bus")
            mdp, = strings(merged,"/__symbols__","mdss_mdp")
            if child["display"] != get_bytes(merged, mdp, "phandle"):
                raise ValueError("Wrong display controller phandle")
            geometry = tuple(struct.unpack(">I", child[n])[0] for n in ("width", "height", "stride"))
            if (child["reg"] != struct.pack(">4I", 0, 0xfc800000, 0, 0xbf0400) or
                    child["format"] != b"x8r8g8b8\0" or geometry != (1200, 2608, 4800)):
                raise ValueError("Framebuffer layout differs from the R40/R41 handoff")
            print(f"base {index}: complete FDT matches the reference overlay, display phandle resolved",flush=True)
        if base:
            raise ValueError("Trailing base DTB data")
        with args.out.open("xb") as out:
            out.write(table)
        print(f"{args.out}  sha256={hashlib.sha256(table).hexdigest()}")


if __name__ == "__main__":
    main()
