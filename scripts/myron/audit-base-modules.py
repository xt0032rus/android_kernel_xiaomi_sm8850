#!/usr/bin/env python3
"""Compare extracted Android partition module lists with a kernel build.

Matching names and vermagic identify candidates only. This does not establish
symbol ABI compatibility, hardware applicability, or successful boot.
"""
import argparse
import collections
import json
from pathlib import Path
import subprocess


def module_name(path):
    name = Path(path).name
    if name.endswith('.ko'):
        name = name[:-3]
    return name.replace('-', '_')


def modinfo(path, field):
    result = subprocess.run(['modinfo', '-F', field, str(path)],
                            capture_output=True, text=True, check=False)
    return result.stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base-inspect', type=Path, required=True,
                        help='Directory containing extracted ramdisk, vendor_dlkm and system_dlkm')
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    builtins = {module_name(p) for p in
                (args.kernel_out / 'modules.builtin').read_text().splitlines()}
    candidates = collections.defaultdict(list)
    rejected = 0
    for root in [args.kernel_out, *args.external]:
        for path in sorted(root.rglob('*.ko')):
            magic = modinfo(path, 'vermagic')
            if not magic or magic.split()[0] != release:
                rejected += 1
                continue
            candidates[module_name(path)].append(str(path.resolve()))

    report = {'kernel_release': release, 'scope': 'name and release matching only',
              'rejected_modules': rejected, 'partitions': {}}
    for part in ('ramdisk', 'vendor_dlkm', 'system_dlkm'):
        root = args.base_inspect / part
        lists = sorted(root.rglob('modules.load'))
        if len(lists) != 1:
            raise SystemExit(f'Expected one modules.load in {root}, found {len(lists)}')
        entries = [line.strip() for line in lists[0].read_text().splitlines()
                   if line.strip() and not line.lstrip().startswith('#')]
        result = {'candidate': {}, 'builtin': [], 'missing': [], 'ambiguous': {}}
        for entry in entries:
            name = module_name(entry)
            paths = candidates.get(name, [])
            if name in builtins:
                result['builtin'].append(entry)
            elif len(paths) == 1:
                result['candidate'][entry] = paths[0]
            elif paths:
                result['ambiguous'][entry] = paths
            else:
                result['missing'].append(entry)
        result['total'] = len(entries)
        report['partitions'][part] = result
        print(f"{part}: {len(result['candidate'])} candidates, "
              f"{len(result['builtin'])} built-in, {len(result['missing'])} missing, "
              f"{len(result['ambiguous'])} ambiguous / {len(entries)}")
    args.output.write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n')


if __name__ == '__main__':
    main()
