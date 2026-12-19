#!/usr/bin/env python3
"""Refresh the ROM dependency closure from current Kbuild outputs."""
import argparse
import collections
import json
from pathlib import Path
import subprocess


def key(path):
    return Path(path).name.removesuffix('.ko').removesuffix('.o').replace('-', '_')


def info(path, field):
    return subprocess.check_output(['modinfo', '-F', field, str(path)], text=True).strip()


def roots(values):
    result = {}
    for value in values:
        name, sep, path = value.partition('=')
        if not sep or not name.isidentifier() or name in result:
            raise ValueError(f'invalid root: {value}')
        result[name] = Path(path).resolve()
    return result


def encode(path, mapping):
    for name, root in sorted(mapping.items(), key=lambda item: -len(str(item[1]))):
        if path.is_relative_to(root):
            return '$' + name + '/' + str(path.relative_to(root))
    raise ValueError(f'no root for {path}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seed', type=Path, required=True,
                        help='previous local plan with absolute candidate paths')
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--root', action='append', default=[],
                        help='named output root, for example kernel=/path/to/build')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    mapping = roots(args.root)
    out = args.kernel_out.resolve()
    release = (out / 'include/config/kernel.release').read_text().strip()
    seed = json.loads(args.seed.read_text())
    if seed['kernel_release'] != release:
        parser.error('kernel release differs from seed')
    builtins = {key(p) for p in (out / 'modules.builtin').read_text().splitlines()}
    paths = {}
    # modules.order is authoritative. Old .ko files can remain after a Kconfig change.
    for obj in (out / 'modules.order').read_text().splitlines():
        path = (out / obj).with_suffix('.ko')
        if not path.is_file():
            raise ValueError(f'missing Kbuild output: {path}')
        k = key(path)
        if k in paths:
            raise ValueError(f'ambiguous kernel module: {k}')
        paths[k] = path
    kernel_keys = set(paths)
    aliases = {}
    for group in seed['groups'].values():
        for k, row in group['modules'].items():
            if row['status'] == 'builtin' and row.get('builtin_module') in builtins:
                aliases[k] = {field: row[field] for field in
                              ('status', 'builtin_module', 'source') if field in row}
            if k in kernel_keys:
                continue
            if row['status'] != 'candidate':
                continue
            path = Path(row['path']).resolve()
            if path.is_relative_to(out):
                continue
            if not path.is_file():
                raise ValueError(f'missing external output: {path}')
            if k in paths and paths[k] != path:
                raise ValueError(f'ambiguous external module: {k}')
            paths[k] = path
    cache = {}

    def inspect(k):
        if k not in cache:
            if k in aliases:
                row = aliases[k]
            elif k in builtins:
                row = {'status': 'builtin'}
            elif k not in paths:
                row = {'status': 'missing'}
            else:
                path = paths[k]
                if key(info(path, 'name') + '.ko') != k:
                    raise ValueError(f'module name mismatch: {path}')
                if info(path, 'vermagic').split()[:1] != [release]:
                    raise ValueError(f'release mismatch: {path}')
                row = {'status': 'candidate', 'path': encode(path, mapping),
                       'depends': [key(x + '.ko') for x in info(path, 'depends').split(',') if x],
                       'softdep': info(path, 'softdep')}
            cache[k] = row
        return cache[k]

    result = {'kernel_release': release, 'scope': seed['scope'],
              'flashable': False, 'groups': {}}
    if 'baseline' in seed:
        result['baseline'] = seed['baseline']
    for name, group in seed['groups'].items():
        pending = collections.deque(map(key, group['load_list']))
        rows = {}
        while pending:
            k = pending.popleft()
            if k in rows:
                continue
            rows[k] = inspect(k)
            pending.extend(rows[k].get('depends', []))
        counts = dict(collections.Counter(r['status'] for r in rows.values()))
        result['groups'][name] = {'load_list': group['load_list'],
                                  'closure_counts': counts, 'modules': rows}
        print(name, counts)
    args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')
    return int(any(r['status'] == 'missing' for g in result['groups'].values()
                   for r in g['modules'].values()))


if __name__ == '__main__':
    raise SystemExit(main())
