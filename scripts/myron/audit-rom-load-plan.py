#!/usr/bin/env python3
"""Compare explicit ROM load lists with a 6.18 build, including recovery."""
import argparse
import collections
import json
from pathlib import Path
import subprocess

from module_inventory import built_modules


def name(path):
    return Path(path).name.removesuffix('.ko').replace('-', '_')


def modinfo(path, field):
    return subprocess.run(['modinfo', '-F', field, str(path)], check=True,
                          capture_output=True, text=True).stdout.strip()


def entries(path):
    return [line.strip() for line in path.read_text().splitlines()
            if line.strip() and not line.lstrip().startswith('#')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--base-inspect', type=Path, required=True)
    parser.add_argument('--system-list', type=Path, required=True)
    parser.add_argument('--boot-list', type=Path, required=True)
    parser.add_argument('--vendor-list', type=Path, required=True)
    parser.add_argument('--recovery-list', type=Path, required=True)
    parser.add_argument('--extra-vendor', action='append', default=[])
    parser.add_argument('--extra-recovery', action='append', default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    builtins = {name(p) for p in (args.kernel_out / 'modules.builtin').read_text().splitlines()}
    files = collections.defaultdict(list)
    for path in built_modules(args.kernel_out, args.external):
        files[name(path)].append(path)
    original = {}
    for part in ('ramdisk', 'vendor_dlkm', 'system_dlkm'):
        for path in sorted((args.base_inspect / part).rglob('*.ko')):
            original.setdefault(name(path), path)

    lists = {
        'system': entries(args.system_list),
        'vendor_boot': entries(args.boot_list),
        'vendor': entries(args.vendor_list) + args.extra_vendor,
        'recovery': entries(args.recovery_list) + args.extra_recovery,
    }
    result = {'kernel_release': release,
              'scope': 'explicit ROM lists; name and declared dependencies only',
              'flashable': False, 'groups': {}}
    info_cache = {}

    def inspect(key):
        if key in info_cache:
            return info_cache[key]
        paths = files[key]
        row = {}
        if key in builtins:
            row['status'] = 'builtin'
        elif len(paths) > 1:
            row.update(status='ambiguous', paths=[str(p) for p in paths])
        elif not paths:
            row['status'] = 'missing'
            if key in original:
                row['original_path'] = str(original[key])
                row['original_depends'] = [name(x) for x in
                    modinfo(original[key], 'depends').split(',') if x]
        else:
            path = paths[0]
            magic = modinfo(path, 'vermagic').split()
            row.update(status='candidate' if magic[:1] == [release] else 'release_mismatch',
                       path=str(path), depends=[name(x) for x in
                           modinfo(path, 'depends').split(',') if x],
                       softdep=modinfo(path, 'softdep'))
        info_cache[key] = row
        return row

    for group, values in lists.items():
        rows = {}
        pending = collections.deque(name(v) for v in values)
        while pending:
            key = pending.popleft()
            if key in rows:
                continue
            row = inspect(key)
            rows[key] = row
            pending.extend(row.get('depends', []))
        counts = dict(collections.Counter(r['status'] for r in rows.values()))
        result['groups'][group] = {'load_list': values, 'closure_counts': counts,
                                   'modules': rows}
        print(group, counts)
    args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')


if __name__ == '__main__':
    main()
