#!/usr/bin/env python3
"""Compare review image payloads with the generated Android module layout."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def unpack(tools, image, dest):
    dest.mkdir()
    flags = subprocess.check_output([sys.executable, str(tools / 'unpack_bootimg.py'),
                                     '--boot_img', str(image), '--out', str(dest),
                                     '--format=mkbootimg'], text=True)
    return shlex.split(flags)


def compare_files(expected, actual):
    names = {p.name for p in expected.iterdir() if p.is_file()}
    found = {p.name for p in actual.iterdir() if p.is_file()}
    if not names or names != found:
        raise ValueError(f'{actual}: missing {names - found}, extra {found - names}')
    for name in sorted(names):
        if digest(expected / name) != digest(actual / name):
            raise ValueError(f'{actual / name}: payload differs')
    return len(names)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('layout', 'system', 'vendor', 'vendor-boot', 'boot', 'kernel',
                 'mkbootimg-dir', 'lz4', 'debugfs', 'e2fsck', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output must be a new file')
    spec = importlib.util.spec_from_file_location(
        'vendor_boot', Path(__file__).with_name('build-vendor-boot-review.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    counts = {}
    with tempfile.TemporaryDirectory(prefix='myron-payload-audit-') as tmp:
        tmp = Path(tmp)
        for group, image in (('system', args.system), ('vendor', args.vendor)):
            subprocess.run([str(args.e2fsck), '-fn', str(image)], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            dest = tmp / group
            dest.mkdir()
            result = subprocess.run([str(args.debugfs), '-R',
                                     f'rdump /lib/modules {dest}', str(image)],
                                    check=True, capture_output=True, text=True)
            actual = dest / 'modules'
            if not actual.is_dir():
                raise ValueError(f'{image}: module directory extraction failed: {result.stderr}')
            counts[group] = compare_files(args.layout / group / 'lib/modules', actual)
        boot = tmp / 'boot'
        unpack(args.mkbootimg_dir, args.boot, boot)
        if digest(boot / 'kernel') != digest(args.kernel):
            raise ValueError('boot kernel differs from build')
        vendor = tmp / 'vendor-boot'
        flags = unpack(args.mkbootimg_dir, args.vendor_boot, vendor)
        fragment = Path(flags[flags.index('--vendor_ramdisk_fragment') + 1])
        data = subprocess.check_output([str(args.lz4), '-d', '-c', str(fragment)])
        dest = tmp / 'ramdisk-modules'
        dest.mkdir()
        for name, raw in module.records(data):
            if name.startswith('lib/modules/'):
                leaf = name.removeprefix('lib/modules/')
                if '/' in leaf or not leaf or (dest / leaf).exists():
                    raise ValueError(f'invalid module entry: {name}')
                fields = [int(raw[i:i + 8], 16) for i in range(6, 110, 8)]
                start = module.align4(110 + fields[11])
                (dest / leaf).write_bytes(raw[start:start + fields[6]])
        counts['vendor_boot'] = compare_files(args.layout / 'vendor_boot/lib/modules', dest)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('x') as out:
        json.dump({'flashable': False, 'files_verified': counts, 'kernel_matches': True,
                   'scope': 'Filesystem and ramdisk payload comparison only.'}, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
