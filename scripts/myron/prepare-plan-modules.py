#!/usr/bin/env python3
"""Strip and sign only the modules selected by a resolved ROM review plan."""
import argparse
import hashlib
import json
from pathlib import Path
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
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--strip-tool', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.kernel_out.resolve()):
        parser.error('output must be a new directory outside the kernel build')
    plan = json.loads(args.plan.read_text())
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    if release != plan['kernel_release']:
        parser.error('kernel release mismatch')
    selected, filenames = {}, {}
    for group in plan['groups'].values():
        for key, row in group['modules'].items():
            if row['status'] == 'builtin':
                continue
            if row['status'] != 'candidate':
                parser.error(f'unresolved: {key}')
            path = Path(row['path']).resolve()
            if key in selected and selected[key] != path:
                parser.error(f'inconsistent candidate: {key}')
            if path.name in filenames and filenames[path.name] != path:
                parser.error(f'duplicate filename: {path.name}')
            if not path.is_file() or path.suffix != '.ko':
                parser.error(f'missing module: {path}')
            if key not in selected:
                def info(field):
                    return subprocess.check_output(
                        ['modinfo', '-F', field, str(path)], text=True).strip()
                deps = [x.replace('-', '_') for x in info('depends').split(',') if x]
                if (info('name').replace('-', '_') != key or deps != row['depends'] or
                        info('vermagic').split()[:1] != [release]):
                    parser.error(f'module metadata changed: {path}')
            selected[key], filenames[path.name] = path, path
    if not selected:
        parser.error('empty plan')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.plan-modules-') as tmp:
        tmp = Path(tmp)
        unsigned = tmp / 'unsigned'
        unsigned.mkdir()
        manifest = {}
        for key, source in sorted(selected.items()):
            dest = unsigned / source.name
            subprocess.run([str(args.strip_tool), '--strip-debug', '-o', str(dest),
                            str(source)], check=True)
            manifest[key] = {'filename': source.name, 'source_sha256': digest(source),
                             'stripped_sha256': digest(dest)}
        subprocess.run(['python3', str(Path(__file__).with_name('sign-module-staging.py')),
                        '--kernel-out', str(args.kernel_out), '--staging', str(unsigned),
                        '--output', str(tmp / 'signed')], check=True)
        for row in manifest.values():
            row['signed_sha256'] = digest(tmp / 'signed' / row['filename'])
        (tmp / 'signed' / 'module-hashes.json').write_text(json.dumps({
            'kernel_release': release, 'modules': manifest,
            'scope': 'Signed review modules; no device or AVB validation.'
        }, indent=2) + '\n')
        (tmp / 'signed').rename(args.output)
    print(f'Prepared {len(selected)} signed review modules')


if __name__ == '__main__':
    main()
