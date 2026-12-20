#!/usr/bin/env python3
"""Package the exact original target-files partitions for experimental rollback."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import tempfile
import zipfile

PARTS = ('system_dlkm', 'vendor_dlkm', 'vendor_boot', 'boot', 'vbmeta_system', 'vbmeta')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--install-manifest', required=True, type=Path)
    parser.add_argument('--original-images', required=True, type=Path)
    parser.add_argument('--zero-pad-vbmeta', action='store_true',
                        help='assume zero-filled tails of shorter original vbmeta partitions')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.install_manifest.read_text())
    if (manifest.get('device') != 'myron' or
            manifest.get('experimental_installation') is not True or
            manifest.get('offline_avb_verified') is not True or
            set(manifest.get('images', {})) != set(PARTS) or
            set(manifest.get('base_sha256', {})) != set(PARTS)):
        parser.error('expected a verified experimental Myron installation manifest')
    if args.output.exists():
        parser.error('output already exists')
    entries = {}
    for part in PARTS:
        item = manifest['images'][part]
        size = item['partition_size']
        data = (args.original_images / (part + '.img')).read_bytes()
        if len(data) != size:
            if not (args.zero_pad_vbmeta and part in ('vbmeta', 'vbmeta_system')
                    and 0 < len(data) < size):
                parser.error(f'{part}: original size mismatch')
            data += bytes(size - len(data))
        if digest(data) != manifest['base_sha256'][part]:
            parser.error(f'{part}: original hash mismatch')
        new_hash = item['sha256']
        if len(new_hash) != 64 or any(c not in '0123456789abcdef' for c in new_hash):
            parser.error(f'{part}: invalid experimental hash')
        entries[part] = (data, new_hash)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(dir=args.output.parent, suffix='.zip.tmp')
    os.close(fd)
    try:
        with zipfile.ZipFile(temporary, 'w', compression=zipfile.ZIP_STORED) as archive:
            script = Path(__file__).with_name('recovery-restore-binary.sh')
            archive.write(script, 'META-INF/com/google/android/update-binary')
            archive.writestr('META-INF/com/google/android/updater-script', '# Myron restore\n')
            for part, (data, new_hash) in entries.items():
                archive.writestr(f'kernel/{part}.img', data)
                archive.writestr(f'kernel/{part}.meta', f'{len(data)} {digest(data)}\n')
                archive.writestr(f'kernel/{part}.base-sha256', new_hash + '\n')
            archive.writestr('kernel/restore-info.json', json.dumps({
                'device': 'myron', 'scope': 'Original target-files partitions; vbmeta tails may be zero padded.',
                'original_sha256': manifest['base_sha256'],
                'experimental_sha256': {part: row[1] for part, row in entries.items()}
            }, indent=2) + '\n')
        with zipfile.ZipFile(temporary) as archive:
            if archive.testzip() is not None:
                raise ValueError('ZIP CRC verification failed')
            for part, (data, _) in entries.items():
                if digest(archive.read(f'kernel/{part}.img')) != manifest['base_sha256'][part]:
                    raise ValueError(f'{part}: archived hash mismatch')
        os.chmod(temporary, 0o644)
        os.link(temporary, args.output)
    finally:
        os.unlink(temporary)


if __name__ == '__main__':
    main()
