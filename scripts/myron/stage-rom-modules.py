#!/usr/bin/env python3
"""Stage signed modules against the ROM load lists for review.

The output is never a partition image. Recovery is staged separately as a
view of its load list, not as a claim about physical ramdisk placement.
"""
import argparse
import collections
import hashlib
import re
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

MAGIC = b'~Module signature appended~\n'
BASE_PART = {'system': 'system_dlkm', 'vendor_boot': 'ramdisk',
             'vendor': 'vendor_dlkm', 'recovery': 'ramdisk'}


def module_name(path):
    return Path(path).name.removesuffix('.ko').replace('-', '_')


def original_paths(base, part):
    roots = list((base / part / 'lib/modules').glob('*'))
    if len(roots) != 1 or not roots[0].is_dir():
        raise ValueError(f'{part}: expected one module directory')
    root = roots[0]
    paths = collections.defaultdict(list)
    for path in sorted(root.rglob('*.ko')):
        paths[module_name(path)].append(path.relative_to(root))
    preferred = {}
    load = root / 'modules.load'
    if load.is_file():
        for line in load.read_text().splitlines():
            entry = Path(line.strip())
            if entry in paths.get(module_name(entry), []):
                preferred[module_name(entry)] = entry
    return root, paths, preferred


def choose_path(key, entries, paths, preferred):
    matches = paths.get(key, [])
    for entry in entries:
        entry = Path(entry)
        if entry in matches:
            return entry
    if key in preferred:
        return preferred[key]
    if len(matches) == 1:
        return matches[0]
    if len(matches) > 1:
        raise ValueError(f'{key}: ambiguous original paths: {matches}')
    return Path('extra/myron') / (key + '.ko')


def verify_signed(signed, unsigned, cert, tmp):
    data = signed.read_bytes()
    if not data.endswith(MAGIC):
        raise ValueError(f'{signed}: missing signature')
    end = len(data) - len(MAGIC)
    if end < 12:
        raise ValueError(f'{signed}: invalid signature trailer')
    fields = struct.unpack('>BBBBB3xI', data[end - 12:end])
    size = fields[-1]
    if fields[:5] != (0, 0, 2, 0, 0) or not 0 < size <= end - 12:
        raise ValueError(f'{signed}: invalid signature trailer')
    payload = data[:end - 12 - size]
    if hashlib.sha256(payload).digest() != hashlib.sha256(unsigned.read_bytes()).digest():
        raise ValueError(f'{signed}: payload differs from {unsigned}')
    (tmp / 'payload').write_bytes(payload)
    (tmp / 'sig').write_bytes(data[end - 12 - size:end - 12])
    subprocess.run(['openssl', 'cms', '-verify', '-binary', '-inform', 'DER',
                    '-in', str(tmp / 'sig'), '-content', str(tmp / 'payload'),
                    '-certfile', str(cert), '-nointern', '-noverify', '-out', '/dev/null'],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--base-inspect', type=Path, required=True)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--signed', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--allow-incomplete', action='store_true',
                        help='write a review-only layout even when entries are missing')
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.signed.resolve()):
        parser.error('output must be a new directory outside the signed input')
    plan = json.loads(args.plan.read_text())
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    if plan['kernel_release'] != release or not release.startswith('6.18.'):
        parser.error('plan and kernel release must match 6.18')
    for group in BASE_PART:
        for key in plan['groups'][group]['modules']:
            if not re.fullmatch(r'[A-Za-z0-9_]+', key):
                parser.error(f'invalid module name: {key!r}')
    unresolved = sum(row['status'] not in ('candidate', 'builtin')
                     for group in BASE_PART
                     for row in plan['groups'][group]['modules'].values())
    if unresolved and not args.allow_incomplete:
        parser.error(f'{unresolved} unresolved group entries; use --allow-incomplete for review')
    cert = args.kernel_out / 'certs/signing_key.x509'
    report = {'kernel_release': release, 'flashable': False, 'groups': {},
              'scope': 'Review layouts only. No depmod, partition images or AVB validation.'}
    layouts = {}
    verified = {}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.rom-stage-') as tmp:
        tmp = Path(tmp)
        stage = tmp / 'layout'
        stage.mkdir()
        subprocess.run(['openssl', 'x509', '-inform', 'DER', '-in', str(cert),
                        '-out', str(tmp / 'cert.pem')], check=True)
        originals = {part: original_paths(args.base_inspect, part)
                     for part in set(BASE_PART.values())}
        for group, part in BASE_PART.items():
            root, paths, preferred = originals[part]
            if group == 'recovery':
                paths = dict(paths)
                preferred = dict(preferred)
                for other in ('vendor_dlkm', 'system_dlkm'):
                    _, other_paths, other_preferred = originals[other]
                    for key, values in other_paths.items():
                        paths.setdefault(key, values)
                    for key, value in other_preferred.items():
                        preferred.setdefault(key, value)
            rows = plan['groups'][group]
            missing = []
            load = []
            selected = {}
            entries_by_key = collections.defaultdict(list)
            for entry in rows['load_list']:
                entries_by_key[module_name(entry)].append(entry)
            for key, row in rows['modules'].items():
                status = row['status']
                if status == 'builtin':
                    continue
                if status != 'candidate':
                    missing.append({'name': key, 'status': status})
                    continue
                unsigned = Path(row['path'])
                signed = args.signed / unsigned.name
                if key not in verified:
                    verify_signed(signed, unsigned, tmp / 'cert.pem', tmp)
                    verified[key] = (signed, unsigned)
                elif verified[key] != (signed, unsigned):
                    raise ValueError(f'{key}: inconsistent candidate paths')
                rel = choose_path(key, entries_by_key[key], paths, preferred)
                if rel in selected.values():
                    raise ValueError(f'{group}: duplicate destination {rel}')
                selected[key] = rel
                dest = stage / group / 'lib/modules' / release / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(signed, dest)
            for entry in rows['load_list']:
                key = module_name(entry)
                if key in selected:
                    load.append(selected[key].as_posix())
            dest = stage / group / 'lib/modules' / release
            dest.mkdir(parents=True, exist_ok=True)
            (dest / 'modules.load').write_text(''.join(x + '\n' for x in load))
            for filename in ('modules.blocklist', 'modules.options'):
                source = root / filename
                if source.is_file():
                    shutil.copy2(source, dest / filename)
            report['groups'][group] = {'staged_modules': len(selected),
                                       'load_entries': len(load),
                                       'unresolved': missing}
            layouts[group] = missing
        (stage / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
        unresolved = sum(len(x) for x in layouts.values())
        if unresolved and not args.allow_incomplete:
            raise SystemExit(f'{unresolved} unresolved group entries; use --allow-incomplete for review')
        stage.rename(args.output)
    for group, info in report['groups'].items():
        print(f"{group}: {info['staged_modules']} staged, {len(info['unresolved'])} unresolved")
    print('Review layout only. No flashable images were created.')


if __name__ == '__main__':
    main()
