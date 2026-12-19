#!/usr/bin/env python3
"""Build a signed boot image for inspection. This is not a recovery installer.

The caller supplies the exact ROM's signing key and partition size. A valid
AVB signature alone does not establish that the device will accept the image.
"""
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile


def run(*args, capture=False):
    return subprocess.run([str(x) for x in args], check=True, text=True,
                          stdout=subprocess.PIPE if capture else None).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('template', 'kernel', 'mkbootimg', 'unpack-bootimg', 'avbtool',
                 'key', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--partition-size', type=int, required=True)
    parser.add_argument('--rollback-index', type=int, required=True)
    parser.add_argument('--algorithm', default='SHA256_RSA4096')
    parser.add_argument('--prop', action='append', default=[])
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve() == args.template.resolve():
        parser.error('Output must be a new file')
    with tempfile.TemporaryDirectory(prefix='myron-boot-preview-') as tmp:
        tmp = Path(tmp)
        unpacked = tmp / 'unpacked'
        options = shlex.split(run(args.unpack_bootimg, '--boot_img', args.template,
                                  '--out', unpacked, '--format', 'mkbootimg',
                                  capture=True))
        if '--header_version' not in options or options[options.index('--header_version') + 1] != '4':
            parser.error('Only boot header version 4 is supported')
        if '--kernel' not in options:
            parser.error('Template has no kernel')
        options[options.index('--kernel') + 1] = str(args.kernel.resolve())
        image = tmp / 'boot.img'
        run(args.mkbootimg, *options, '-o', image)
        command = [args.avbtool, 'add_hash_footer', '--image', image,
                   '--partition_name', 'boot', '--partition_size', args.partition_size,
                   '--algorithm', args.algorithm, '--key', args.key,
                   '--rollback_index', args.rollback_index]
        for prop in args.prop:
            command.extend(['--prop', prop])
        run(*command)
        run(args.avbtool, 'verify_image', '--image', image, '--key', args.key)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        # Exclusive creation protects existing artifacts from accidental replacement.
        with args.output.open('xb') as dest, image.open('rb') as src:
            import shutil
            shutil.copyfileobj(src, dest)


if __name__ == '__main__':
    main()
