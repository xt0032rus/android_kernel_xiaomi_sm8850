#!/usr/bin/env python3
"""Build non-flashable DLKM filesystem previews using the ROM's host tools."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

PARTS = {'system_dlkm': 'system', 'vendor_dlkm': 'vendor'}


def fs_config(source, tree, part):
    """Retain ROM ownership/modes for existing paths and add new module files."""
    original = {}
    for line in source.read_text().splitlines():
        if line.startswith(' '):
            original[''] = line
        elif ' ' in line:
            key, rest = line.split(' ', 1)
            original[key] = line
    lines = [original.get('', ' 0 0 755 capabilities=0x0')]
    for path in sorted(tree.rglob('*')):
        key = part + '/' + path.relative_to(tree).as_posix()
        mode = '755' if path.is_dir() and not path.is_symlink() else '644'
        lines.append(original.get(key, f'{key} 0 0 {mode} capabilities=0x0'))
    return '\n'.join(lines) + '\n'


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def check_raw_ext4(path):
    with path.open('rb') as f:
        f.seek(1080)
        if f.read(2) != b'\x53\xef':
            raise ValueError(f'{path}: expected a raw ext4 image')


def system_inode_count(tree, requested):
    """Reserve inodes for ext4 metadata as well as all tree entries."""
    entries = sum(1 for _ in tree.rglob('*')) + 1
    if requested < entries + 32:
        raise ValueError(f'system inode count must be at least {entries + 32}')
    return str(requested)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--layout', type=Path, required=True, help='Android metadata review layout')
    parser.add_argument('--target-files', type=Path, required=True, help='Extracted ROM target-files')
    parser.add_argument('--rom-output', type=Path, required=True, help='ROM product output with original images')
    parser.add_argument('--host-bin', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True, help='New review directory')
    parser.add_argument('--allow-incomplete', action='store_true')
    parser.add_argument('--system-inode-count', type=int,
                        help='Explicit ext4 inode count for system_dlkm')
    args = parser.parse_args()
    if args.output.exists() or any(args.output.resolve().is_relative_to(p.resolve())
                                   for p in (args.layout, args.target_files, args.rom_output)):
        parser.error('output must be a new directory outside the inputs')
    report = json.loads((args.layout / 'report.json').read_text())
    if any(report.get('unresolved', {}).values()) and not args.allow_incomplete:
        parser.error('unresolved modules require --allow-incomplete')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env['PATH'] = str(args.host_bin.resolve()) + os.pathsep + env['PATH']
    results = {}
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.dlkm-review-') as tmp:
        tmp = Path(tmp)
        output = tmp / 'images'
        output.mkdir()
        for part, group in PARTS.items():
            source = args.target_files / part.upper()
            tree = tmp / part
            def ignore(path, names):
                return ['modules'] if Path(path) == source / 'lib' and 'modules' in names else []
            shutil.copytree(source, tree, symlinks=True, ignore=ignore)
            dest = tree / 'lib/modules'
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(args.layout / group / 'lib/modules', dest)
            config = tmp / (part + '-fsconfig.txt')
            config.write_text(fs_config(args.target_files / 'META' / (part + '_filesystem_config.txt'),
                                        tree, part))
            info_path = args.rom_output / 'obj/PACKAGING' / (part + '_intermediates') / (part + '_image_info.txt')
            info = dict(line.split('=', 1) for line in info_path.read_text().splitlines()
                        if line and not line.startswith('#'))
            original = args.rom_output / (part + '.img')
            check_raw_ext4(original)
            size = original.stat().st_size
            props = {
                'mount_point': part, 'partition_name': part, 'fs_type': 'ext4',
                'partition_size': str(size), 'disable_sparse': 'true',
                'journal_size': info.get(part + '_journal_size', '0'),
                'ext_mkuserimg': 'mkuserimg_mke2fs', 'fs_config': str(config),
                'selinux_fc': str((args.target_files / 'META/file_contexts.bin').resolve()),
                'avb_hashtree_enable': 'true', 'avb_avbtool': 'avbtool',
                'avb_add_hashtree_footer_args': info['avb_' + part + '_add_hashtree_footer_args'],
                'skip_fsck': 'true',
            }
            if part == 'system_dlkm' and args.system_inode_count is not None:
                props['extfs_inode_count'] = system_inode_count(tree, args.system_inode_count)
            propfile = tmp / (part + '.properties')
            propfile.write_text(''.join(f'{k}={v}\n' for k, v in props.items()))
            image = output / (part + '.img')
            subprocess.run(['build_image', str(tree), str(propfile), str(image), ''],
                           env=env, check=True)
            if image.stat().st_size != size:
                raise ValueError(f'{part}: image size differs from ROM image')
            subprocess.run(['avbtool', 'verify_image', '--image', str(image),
                            '--accept_zeroed_hashtree'], env=env, check=True)
            results[part] = {'size': size, 'sha256': digest(image)}
        (output / 'report.json').write_text(json.dumps({
            'flashable': False, 'kernel_release': report['kernel_release'],
            'scope': 'Review filesystem images with AVB footers. '
                     'Root vbmeta and device compatibility have not been validated.',
            'images': results,
        }, indent=2) + '\n')
        output.rename(args.output)


if __name__ == '__main__':
    main()
