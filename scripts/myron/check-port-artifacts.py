#!/usr/bin/env python3
"""Check basic format of Myron build outputs. This does not establish bootability."""

import argparse
import hashlib
from pathlib import Path
import struct
import sys

DTBS = (
    "canoe.dtb",
    "myron-sm8850-overlay.dtbo",
    "audio/myron-audio-mtp.dtbo",
    "display/display/myron-sde-display-mtp-overlay.dtbo",
    "camera/myron-sm8850-camera-sensor.dtbo",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path, help="kernel output directory")
    parser.add_argument("--display-module", type=Path, required=True)
    args = parser.parse_args()
    dt_dir = args.out / "arch/arm64/boot/dts/vendor/qcom"
    artifacts = [(args.out / "arch/arm64/boot/Image", "image"),
                 (args.display_module, "module")]
    artifacts += [(dt_dir / name, "fdt") for name in DTBS]
    failed = False
    for path, kind in artifacts:
        try:
            data = path.read_bytes()
            if kind == "image":
                valid = len(data) >= 64 and data[56:60] == b"ARM\x64"
            elif kind == "module":
                valid = (len(data) >= 20 and data[:6] == b"\x7fELF\x02\x01"
                         and struct.unpack_from("<H", data, 18)[0] == 183)
            else:
                valid = (len(data) >= 40 and data[:4] == b"\xd0\x0d\xfe\xed"
                         and 40 <= struct.unpack_from(">I", data, 4)[0] <= len(data))
            if not valid:
                raise ValueError(f"invalid {kind} header")
            print(f"OK {path} {len(data)} {hashlib.sha256(data).hexdigest()}")
        except (OSError, ValueError) as exc:
            print(f"FAIL {path}: {exc}", file=sys.stderr)
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
