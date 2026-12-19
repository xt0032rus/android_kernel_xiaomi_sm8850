#!/usr/bin/env python3
"""Create a guarded experimental installer manifest from an AVB audit."""
import argparse
import hashlib
import json
from pathlib import Path

PARTS = {'boot', 'vendor_boot', 'system_dlkm', 'vendor_dlkm', 'vbmeta', 'vbmeta_system'}


def digest(path, pad=0):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    if pad:
        h.update(bytes(pad))
    return h.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--avb-report', type=Path, required=True)
    parser.add_argument('--base-images', type=Path, required=True)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--replacement', action='append', required=True)
    parser.add_argument('--zero-pad-vbmeta', action='store_true',
                        help='assume zero-filled tails for shorter base vbmeta partitions')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    audit = json.loads(args.avb_report.read_text())['replacements']
    plan = json.loads(args.plan.read_text())
    if set(audit) != PARTS or any(row['status'] not in ('candidate', 'builtin')
                                  for group in plan['groups'].values()
                                  for row in group['modules'].values()):
        parser.error('incomplete AVB audit or module plan')
    release = plan['kernel_release']
    if not release.startswith('6.18.'):
        parser.error('expected a Linux 6.18 plan')
    images = {}
    for value in args.replacement:
        name, sep, path = value.partition('=')
        path = Path(path).resolve()
        if not sep or name not in PARTS or name in images or not path.is_file():
            parser.error(f'invalid replacement: {value}')
        size = path.stat().st_size
        sha = digest(path)
        if audit[name] != {'size': size, 'sha256': sha}:
            parser.error(f'{name}: image differs from AVB audit')
        images[name] = {'path': str(path), 'partition_size': size, 'sha256': sha}
    if set(images) != PARTS:
        parser.error('all six replacements are required')
    base = {}
    for name in sorted(PARTS):
        path = args.base_images / (name + '.img')
        difference = images[name]['partition_size'] - path.stat().st_size
        if difference < 0 or (difference and
                (name not in ('vbmeta', 'vbmeta_system') or not args.zero_pad_vbmeta)):
            parser.error(f'{name}: base image size differs from partition size')
        base[name] = digest(path, difference)
    manifest = {'device': 'myron', 'kernel_release': release, 'flashable': False,
                'experimental_installation': True, 'offline_avb_verified': True,
                'scope': 'Experimental. Device boot and rollback state unverified. '
                         'Base vbmeta tails are assumed zero when padded.',
                'base_sha256': base, 'images': images}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('x') as out:
        json.dump(manifest, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
