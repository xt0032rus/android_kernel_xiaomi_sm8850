#!/usr/bin/env python3
"""Replace the module tree in a Myron vendor_boot v4 preview.

Preserves non-module cpio records and uses the ROM's mkbootimg and AVB tools.
The result is a review image, never an installation package.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import shlex
import subprocess
import sys
import tempfile

NEWC = b'070701'
MODULE_PREFIX = 'lib/modules/'


def align4(n):
    return (n + 3) & ~3


def records(data):
    """Yield (name, raw record) from a single newc archive."""
    offset = 0
    while offset < len(data):
        start = offset
        header = data[offset:offset + 110]
        if len(header) != 110 or header[:6] != NEWC:
            raise ValueError(f'invalid newc header at {offset}')
        try:
            fields = [int(header[i:i + 8], 16) for i in range(6, 110, 8)]
        except ValueError as exc:
            raise ValueError('invalid newc fields') from exc
        size, namesize = fields[6], fields[11]
        offset += 110
        name_bytes = data[offset:offset + namesize]
        if not namesize or len(name_bytes) != namesize or name_bytes[-1:] != b'\0':
            raise ValueError('invalid newc name')
        name = name_bytes[:-1].decode('utf-8')
        path = PurePosixPath(name)
        if path.is_absolute() or '..' in path.parts:
            raise ValueError(f'unsafe cpio path: {name}')
        offset = align4(offset + namesize)
        end = align4(offset + size)
        if end > len(data):
            raise ValueError('truncated newc data')
        yield name, data[start:end]
        offset = end
        if name == 'TRAILER!!!':
            if any(data[offset:]):
                raise ValueError('unexpected data after cpio trailer')
            return
    raise ValueError('missing cpio trailer')


def new_record(name, content, inode):
    encoded = name.encode() + b'\0'
    fields = [inode, 0o100644, 0, 0, 1, 0, len(content), 0, 0, 0, 0, len(encoded), 0]
    header = NEWC + ''.join(f'{v:08x}' for v in fields).encode()
    prefix = header + encoded
    prefix += bytes(align4(len(prefix)) - len(prefix))
    return prefix + content + bytes(align4(len(content)) - len(content))


def replace_modules(data, module_dir):
    entries = list(records(data))
    names = [name for name, _ in entries]
    if len(set(names)) != len(names) or 'lib/modules' not in names:
        raise ValueError('expected a unique lib/modules directory')
    files = sorted(module_dir.iterdir())
    if not files or any(not p.is_file() or p.is_symlink() or
                        not (p.name.endswith('.ko') or p.name.startswith('modules.'))
                        for p in files):
        raise ValueError('invalid module layout')
    kept = []
    for name, raw in entries:
        if name.startswith(MODULE_PREFIX):
            leaf = name[len(MODULE_PREFIX):]
            if '/' in leaf or not (leaf.endswith('.ko') or leaf.startswith('modules.')):
                raise ValueError(f'unexpected module tree entry: {name}')
            continue
        if name == 'TRAILER!!!':
            break
        kept.append(raw)
    for inode, path in enumerate(files, 0x70000000):
        kept.append(new_record(MODULE_PREFIX + path.name, path.read_bytes(), inode))
    kept.append(entries[-1][1])
    result = b''.join(kept)
    return result + bytes((-len(result)) % 512)


def sha(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def unpack(tools, image, directory):
    cmd = [sys.executable, str(tools / 'unpack_bootimg.py'), '--boot_img', str(image),
           '--out', str(directory), '--format=mkbootimg']
    return shlex.split(subprocess.check_output(cmd, text=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--template', type=Path, required=True)
    parser.add_argument('--layout', type=Path, required=True)
    parser.add_argument('--mkbootimg-dir', type=Path, required=True)
    parser.add_argument('--host-bin', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--allow-incomplete', action='store_true')
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.layout.resolve()):
        parser.error('output must be a new directory outside the layout')
    report = json.loads((args.layout / 'report.json').read_text())
    if any(report.get('unresolved', {}).values()) and not args.allow_incomplete:
        parser.error('unresolved modules require --allow-incomplete')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.vendor-boot-') as tmp:
        tmp = Path(tmp).resolve()
        source = tmp / 'source'
        source.mkdir()
        flags = unpack(args.mkbootimg_dir, args.template, source)
        if flags[flags.index('--header_version') + 1] != '4' or flags.count('--vendor_ramdisk_fragment') != 1:
            raise ValueError('only a single-fragment vendor_boot v4 is supported')
        fragment_index = flags.index('--vendor_ramdisk_fragment') + 1
        fragment = Path(flags[fragment_index])
        lz4 = str(args.host_bin / 'lz4')
        original = subprocess.check_output([lz4, '-d', '-c', str(fragment)], stderr=subprocess.PIPE)
        updated = replace_modules(original, args.layout / 'vendor_boot/lib/modules')
        list(records(updated))  # Validate the rebuilt archive before compression.
        cpio = tmp / 'ramdisk.cpio'
        cpio.write_bytes(updated)
        compressed = tmp / 'ramdisk.lz4'
        with compressed.open('wb') as out:
            subprocess.run([lz4, '-l', '-12', '-c', str(cpio)], stdout=out,
                           stderr=subprocess.PIPE, check=True)
        flags[fragment_index] = str(compressed)
        image_dir = tmp / 'output'
        image_dir.mkdir()
        image = image_dir / 'vendor_boot.img'
        subprocess.run([sys.executable, str(args.mkbootimg_dir / 'mkbootimg.py'),
                        *flags, '--vendor_boot', str(image)], check=True)
        avb = str(args.host_bin / 'avbtool')
        info = subprocess.check_output([avb, 'info_image', '--image', str(args.template)], text=True)
        if not (re.search(r'^Algorithm: +NONE$', info, re.M)
                and re.search(r'^      Partition Name: +vendor_boot$', info, re.M)
                and re.search(r'^Rollback Index: +0$', info, re.M)
                and len(re.findall(r'^Flags: +0$', info, re.M)) == 1
                and re.search(r'^      Flags: +0$', info, re.M)
                and re.search(r'^Rollback Index Location: +0$', info, re.M)
                and info.count(' descriptor:') == 1
                and '    Hash descriptor:' in info):
            raise ValueError('expected unsigned vendor_boot AVB footer')
        salt = re.search(r'^      Salt: +([0-9a-f]+)$', info, re.M)
        algorithm = re.search(r'^      Hash Algorithm: +([a-z0-9]+)$', info, re.M)
        if not salt or not algorithm:
            raise ValueError('missing AVB hash parameters')
        props = re.findall(r"^    Prop: ([^ ]+) -> '(.*)'$", info, re.M)
        command = [avb, 'add_hash_footer', '--image', str(image), '--partition_name', 'vendor_boot',
                   '--partition_size', str(args.template.stat().st_size), '--salt', salt.group(1),
                   '--hash_algorithm', algorithm.group(1)]
        for key, value in props:
            command.extend(['--prop', key + ':' + value])
        subprocess.run(command, check=True)
        subprocess.run([avb, 'verify_image', '--image', str(image)], check=True)
        check = tmp / 'check'
        check.mkdir()
        new_flags = unpack(args.mkbootimg_dir, image, check)
        new_fragment = Path(new_flags[new_flags.index('--vendor_ramdisk_fragment') + 1])
        unpacked = subprocess.check_output([lz4, '-d', '-c', str(new_fragment)], stderr=subprocess.PIPE)
        if unpacked != updated:
            raise ValueError('ramdisk round trip failed')
        for name in ('dtb', 'bootconfig'):
            if (source / name).read_bytes() != (check / name).read_bytes():
                raise ValueError(f'{name} changed')
        if image.stat().st_size != args.template.stat().st_size:
            raise ValueError('partition size changed')
        (image_dir / 'report.json').write_text(json.dumps({
            'flashable': False, 'kernel_release': report['kernel_release'],
            'template_sha256': sha(args.template), 'image_sha256': sha(image),
            'size': image.stat().st_size,
            'scope': 'Review image. AVB footer verified; root vbmeta and device untested.',
        }, indent=2) + '\n')
        image_dir.rename(args.output)


if __name__ == '__main__':
    main()
