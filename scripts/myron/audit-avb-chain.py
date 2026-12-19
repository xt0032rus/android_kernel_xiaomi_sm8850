#!/usr/bin/env python3
"""Verify a review image set against the original ROM's AVB chain."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--product', type=Path, required=True)
    parser.add_argument('--avbtool', type=Path, required=True)
    parser.add_argument('--root-key', type=Path, required=True)
    parser.add_argument('--replacement', action='append', required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    replacements = {}
    for value in args.replacement:
        name, sep, path = value.partition('=')
        path = Path(path).resolve()
        if not sep or not re.fullmatch(r'[a-z0-9_]+', name) or name in replacements:
            parser.error(f'invalid replacement: {value}')
        if not path.is_file():
            parser.error(f'missing image: {path}')
        replacements[name] = path
    if args.output.exists():
        parser.error('output must be a new file')
    with tempfile.TemporaryDirectory(prefix='myron-avb-audit-') as tmp:
        tmp = Path(tmp)
        for image in args.product.glob('*.img'):
            if image.stem not in replacements:
                (tmp / image.name).symlink_to(image.resolve())
        for name, image in replacements.items():
            (tmp / (name + '.img')).symlink_to(image)
        subprocess.run([str(args.avbtool), 'verify_image', '--image', str(tmp / 'vbmeta.img'),
                        '--key', str(args.root_key.resolve()), '--follow_chain_partitions'],
                       check=True)
    report = {'flashable': False, 'scope': 'AVB signatures and descriptors verified against '
              'the supplied root key. Device trust and rollback state remain unknown.',
              'replacements': {name: {'size': path.stat().st_size, 'sha256': digest(path)}
                               for name, path in replacements.items()}}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('x') as out:
        json.dump(report, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
