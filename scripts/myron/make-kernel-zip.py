#!/usr/bin/env python3
"""Package complete raw Myron kernel images for a recovery installer.

The manifest must refer to a mutually compatible set of images built for the
same ROM. This tool verifies file integrity and basic formats, not bootability
or AVB chain compatibility. Sparse images are not accepted.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import tempfile
import zipfile

PARTS = ('system_dlkm', 'vendor_dlkm', 'vendor_boot', 'boot', 'vbmeta_system', 'vbmeta')


def sha256(stream):
    digest = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b''):
        digest.update(chunk)
    return digest.hexdigest()


def validate_format(path, part):
    with path.open('rb') as f:
        header = f.read(2048)
    if part == 'boot':
        valid = header.startswith(b'ANDROID!')
    elif part == 'vendor_boot':
        valid = header.startswith(b'VNDRBOOT')
    elif part in ('vbmeta', 'vbmeta_system'):
        valid = header.startswith(b'AVB0')
    else:
        valid = (header[1080:1082] == b'\x53\xef' or
                 header[1024:1028] == b'\xe2\xe1\xf5\xe0')
    if not valid:
        raise ValueError(f'{part}: unsupported raw image format: {path}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--experimental', action='store_true',
                        help='allow an explicitly marked, offline-verified experimental installer')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    if manifest.get('flashable') is False:
        if not (args.experimental and manifest.get('experimental_installation') is True):
            parser.error('non-flashable manifest requires explicit experimental opt-in')
        if manifest.get('offline_avb_verified') is not True:
            parser.error('experimental installer requires offline AVB verification')
    if manifest.get('device') != 'myron':
        parser.error('manifest device must be myron')
    if not manifest.get('kernel_release', '').startswith('6.18.'):
        parser.error('manifest must identify a 6.18 kernel release')
    base_hashes = manifest.get('base_sha256', {})
    if set(base_hashes) != set(PARTS) or any(
            not isinstance(value, str) or len(value) != 64 or
            any(c not in '0123456789abcdef' for c in value)
            for value in base_hashes.values()):
        parser.error('base_sha256 must contain SHA-256 hashes for all six partitions')
    images = manifest.get('images', {})
    if set(images) != set(PARTS):
        parser.error('manifest must contain the four kernel partitions and both vbmeta images')
    if args.output.exists():
        parser.error('output already exists')

    entries = {}
    for part in PARTS:
        item = images[part]
        path = (args.manifest.parent / item['path']).resolve()
        size = item['partition_size']
        if not isinstance(size, int) or size <= 0 or path.stat().st_size != size:
            parser.error(f'{part}: image must fill the declared partition size')
        validate_format(path, part)
        with path.open('rb') as f:
            digest = sha256(f)
        if digest != item['sha256']:
            parser.error(f'{part}: SHA-256 mismatch')
        entries[part] = (path, size, digest)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(dir=args.output.parent, suffix='.zip.tmp')
    os.close(fd)
    try:
        with zipfile.ZipFile(temporary, 'w', compression=zipfile.ZIP_STORED,
                             allowZip64=True) as archive:
            script = Path(__file__).with_name('recovery-update-binary.sh')
            archive.write(script, 'META-INF/com/google/android/update-binary')
            archive.writestr('META-INF/com/google/android/updater-script', '# Myron kernel\n')
            for part, (path, size, digest) in entries.items():
                archive.write(path, f'kernel/{part}.img')
                archive.writestr(f'kernel/{part}.meta', f'{size} {digest}\n')
            for part, digest in base_hashes.items():
                archive.writestr(f'kernel/{part}.base-sha256', digest + '\n')
            archive.writestr('kernel/manifest.json', json.dumps(manifest, indent=2) + '\n')
        # Check the archived bytes, including files changed during packaging.
        with zipfile.ZipFile(temporary) as archive:
            for part, (_, _, digest) in entries.items():
                with archive.open(f'kernel/{part}.img') as f:
                    if sha256(f) != digest:
                        raise ValueError(f'{part}: archived image changed')
        os.chmod(temporary, 0o644)
        os.link(temporary, args.output)
    finally:
        os.unlink(temporary)


if __name__ == '__main__':
    main()
