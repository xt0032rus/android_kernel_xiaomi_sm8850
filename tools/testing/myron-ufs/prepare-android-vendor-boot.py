#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Supply the Canoe VINTF selector in a matched myron vendor_boot v4 image."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from prepare import add_footer, avb_info, base_ids, normalized, sha, tool, unpack_args, vendor_layout
from ramdisk import need

SKU = b"androidboot.product.vendor.sku"
CANOE = SKU + b' = "canoe"'


def parsed_config(program, config):
    result = subprocess.run([program, "-l", config], capture_output=True)
    need(result.returncode == 0 and result.stdout and not result.stderr,
         f"invalid vendor bootconfig: {result.stderr.decode(errors='replace').strip()}")
    return result.stdout.splitlines()


def select_canoe(program, config):
    before = parsed_config(program, config)
    matches = [line for line in before if line.partition(b" = ")[0] == SKU]
    if matches:
        need(matches == [CANOE], "vendor_boot already selects a different vendor SKU")
        return False
    raw = config.read_bytes()
    need(b"\0" not in raw, "expected a text vendor bootconfig without a bootloader trailer")
    newline = b"\r\n" if raw.endswith(b"\r\n") else b"\n"
    config.write_bytes(raw + (b"" if raw.endswith(b"\n") else newline) + SKU + b"=canoe" + newline)
    need(sorted(parsed_config(program, config)) == sorted([*before, CANOE]),
         "unexpected change in parsed bootconfig")
    return True


def prepare(args, work):
    part = "vendor_boot"
    src = args.input.resolve()
    mk = args.mkbootimg_dir.resolve()
    avb_script = args.avbtool.resolve()
    sys.path.insert(0, str(avb_script.parent))
    import avbtool

    metadata = avb_info(avbtool, src, part)
    tool(avb_script, "verify_image", "--image", src)
    fingerprint = metadata["properties"].get("com.android.build.vendor_boot.fingerprint", b"")
    need(fingerprint.partition(b":")[0].split(b"/")[-1] == b"myron", "expected a myron build fingerprint")
    original, readback = work/"input", work/"readback"
    layout = vendor_layout(src)
    mkargs = unpack_args(mk, src, original)
    platforms = {bytes.fromhex(d.get("compatible", "")) for d in base_ids(original/"dtb")}
    need(platforms == {b"qcom,canoe\0", b"qcom,canoep\0"}, "expected the Canoe/CanoeP DTB set")
    bootconfig = Path(mkargs[mkargs.index("--vendor_bootconfig") + 1])
    built = work/"vendor_boot.img"
    if not select_canoe(args.bootconfig_tool, bootconfig):
        shutil.copyfile(src, built)
        return built

    tool(mk/"mkbootimg.py", *mkargs, "--vendor_boot", built)
    add_footer(avb_script, built, part, metadata, args.avb_key, work)
    tool(avb_script, "verify_image", "--image", built)
    need(avb_info(avbtool, built, part) == metadata and vendor_layout(built) == layout,
         "AVB metadata or vendor ramdisk table changed")
    checkargs = unpack_args(mk, built, readback)
    need(normalized(mkargs, original) == normalized(checkargs, readback), "vendor boot parameters changed")
    for index, arg in enumerate(mkargs):
        if arg in ("--dtb", "--vendor_ramdisk_fragment", "--vendor_bootconfig"):
            need(sha(mkargs[index+1]) == sha(checkargs[index+1]), f"{arg}: image readback mismatch")
    return built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mkbootimg-dir", type=Path, required=True)
    parser.add_argument("--avbtool", type=Path, required=True, help="path to AOSP avbtool.py")
    parser.add_argument("--bootconfig-tool", default="bootconfig", help="kernel tools/bootconfig executable")
    parser.add_argument("--avb-key", type=Path, help="original signing key if the input uses signed AVB")
    args = parser.parse_args()
    need(not args.output.exists(), "choose a new output path")
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        built = prepare(args, Path(tmp).resolve())
        os.link(built, args.output)
    print(f"{sha(args.output)}  {args.output}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        sys.exit(f"vendor_boot: {error}")
