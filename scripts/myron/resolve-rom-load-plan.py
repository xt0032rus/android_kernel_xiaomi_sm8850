#!/usr/bin/env python3
"""Resolve a portable Myron ROM plan and verify the current module metadata."""
import argparse
import json
from pathlib import Path
import subprocess


def info(path, field):
    return subprocess.check_output(['modinfo', '-F', field, str(path)], text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--root', action='append', required=True,
                        help='named root, e.g. kernel=/path/to/build')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    roots = {}
    for value in args.root:
        name, sep, path = value.partition('=')
        if not sep or not name.isidentifier() or name in roots:
            parser.error(f'invalid root: {value}')
        roots[name] = Path(path).resolve()
    plan = json.loads(args.plan.read_text())
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    if release != plan['kernel_release']:
        parser.error('kernel release differs from plan')
    builtins = {Path(p).name.removesuffix('.ko').replace('-', '_')
                for p in (args.kernel_out / 'modules.builtin').read_text().splitlines()}
    checked = {}
    for group in plan['groups'].values():
        rows = group['modules']
        for entry in group['load_list']:
            key = Path(entry).name.removesuffix('.ko').replace('-', '_')
            if key not in rows:
                parser.error(f'missing load entry: {entry}')
        for key, row in rows.items():
            if row['status'] == 'builtin':
                if row.get('builtin_module', key) not in builtins:
                    parser.error(f'built-in module missing: {key}')
                continue
            if row['status'] != 'candidate':
                parser.error(f'unresolved entry: {key}')
            if any(dep not in rows for dep in row['depends']):
                parser.error(f'incomplete dependency closure: {key}')
            token, sep, relative = row['path'].partition('/')
            if not sep or not token.startswith('$') or token[1:] not in roots:
                parser.error(f'unknown root in {row["path"]}')
            root = roots[token[1:]]
            path = (root / relative).resolve()
            if not path.is_relative_to(root) or not path.is_file():
                parser.error(f'invalid module path: {path}')
            if path not in checked:
                name = info(path, 'name').replace('-', '_')
                deps = [x.replace('-', '_') for x in info(path, 'depends').split(',') if x]
                magic = info(path, 'vermagic').split()
                checked[path] = (name, deps, magic[:1], info(path, 'softdep'))
            name, deps, magic, softdep = checked[path]
            if (name != key or deps != row['depends'] or
                    magic != [plan['kernel_release']] or softdep != row['softdep']):
                parser.error(f'module metadata changed: {path}')
            row['path'] = str(path)
    with args.output.open('x') as out:
        json.dump(plan, out, indent=2, ensure_ascii=False)
        out.write('\n')
    print(f'Resolved {len(checked)} unique modules')


if __name__ == '__main__':
    main()
