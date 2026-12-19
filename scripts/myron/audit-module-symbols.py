#!/usr/bin/env python3
"""Check versioned imports and duplicate exports in a signed module set."""
import argparse
import collections
import json
from pathlib import Path
import subprocess


def symbols(path, field):
    proc = subprocess.run(['modprobe', '--show-' + field, str(path)],
                          capture_output=True, text=True)
    if proc.returncode and not (field == 'exports' and
                                'No data available' in proc.stderr):
        raise ValueError(f'{path}: {proc.stderr.strip()}')
    return [line.split() for line in proc.stdout.splitlines()
            if len(line.split()) == 2]


def audit(kernel_symvers, modules):
    exports = collections.defaultdict(list)
    for line in kernel_symvers.read_text().splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[2] == 'vmlinux':
            exports[fields[1]].append((fields[0], 'vmlinux'))
    files = sorted(modules.glob('*.ko'))
    if not files:
        raise ValueError('empty module set')
    for path in files:
        for crc, name in symbols(path, 'exports'):
            exports[name].append((crc, path.name))
    duplicates = {name: providers for name, providers in exports.items()
                  if len(providers) > 1}
    missing, mismatches = [], []
    for path in files:
        for crc, name in symbols(path, 'modversions'):
            if name == 'module_layout':
                continue
            if not exports[name]:
                missing.append((path.name, name))
            elif not any(value == crc for value, _ in exports[name]):
                mismatches.append((path.name, name, crc, exports[name]))
    return dict(modules=len(files), duplicates=duplicates,
                mismatches=mismatches, unresolved=missing)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--symvers', type=Path, required=True)
    parser.add_argument('--modules', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = audit(args.symvers, args.modules)
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(f"{result['modules']} modules, {len(result['duplicates'])} duplicate exports, "
          f"{len(result['mismatches'])} CRC mismatches, {len(result['unresolved'])} unresolved")
    return int(any(result[k] for k in ('duplicates', 'mismatches', 'unresolved')))


if __name__ == '__main__':
    raise SystemExit(main())
