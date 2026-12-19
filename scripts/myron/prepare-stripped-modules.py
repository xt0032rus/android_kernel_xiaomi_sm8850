#!/usr/bin/env python3
"""Strip debug sections from one kernel build and sign the resulting modules."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

from module_inventory import built_modules


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--strip-tool', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.kernel_out.resolve()):
        parser.error('output must be a new directory outside the kernel build')
    files = built_modules(args.kernel_out, args.external)
    names = [p.name.replace('-', '_') for p in files]
    if len(set(names)) != len(names) or not files:
        parser.error('empty or duplicate module inventory')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.strip-modules-') as tmp:
        tmp = Path(tmp)
        unsigned = tmp / 'unsigned'
        unsigned.mkdir()
        manifest = {}
        for source in files:
            dest = unsigned / source.name
            subprocess.run([str(args.strip_tool), '--strip-debug', '-o', str(dest),
                            str(source)], check=True)
            manifest[source.name] = {'source_sha256': sha(source), 'stripped_sha256': sha(dest)}
        subprocess.run(['python3', str(Path(__file__).with_name('sign-module-staging.py')),
                        '--kernel-out', str(args.kernel_out), '--staging', str(unsigned),
                        '--output', str(tmp / 'signed')], check=True)
        for name, row in manifest.items():
            row['signed_sha256'] = sha(tmp / 'signed' / name)
        (tmp / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        unsigned.rename(tmp / 'payloads')
        tmp.rename(args.output)


if __name__ == '__main__':
    main()
