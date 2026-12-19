#!/usr/bin/env python3
"""Add explicitly built modules to missing entries in a review load plan."""
import argparse
import collections
import json
from pathlib import Path
import re
import subprocess


def modinfo(path, field):
    return subprocess.check_output(['modinfo', '-F', field, str(path)], text=True).strip()


def normalize(name):
    return name.replace('-', '_')


def inspect_module(path, release):
    if not path.is_file() or path.suffix != '.ko':
        raise ValueError(f'not a module file: {path}')
    key = normalize(modinfo(path, 'name'))
    if not re.fullmatch(r'[A-Za-z0-9_]+', key) or normalize(path.stem) != key:
        raise ValueError(f'invalid module name: {path}')
    magic = modinfo(path, 'vermagic').split()
    if not magic or magic[0] != release:
        raise ValueError(f'release mismatch: {path}')
    return key, {'status': 'candidate', 'path': str(path.resolve()),
                 'depends': [normalize(x) for x in modinfo(path, 'depends').split(',') if x],
                 'softdep': modinfo(path, 'softdep'), 'source': 'explicit build'}


def extend(plan, additions, dependencies=None):
    dependencies = dependencies or {}
    groups = plan['groups']
    for key in additions:
        rows = [g['modules'][key] for g in groups.values() if key in g['modules']]
        if not rows or any(r['status'] != 'missing' for r in rows):
            raise ValueError(f'{key}: expected only missing entries in the original plan')
    known = {}
    for group in groups.values():
        for key, row in group['modules'].items():
            if row['status'] in ('candidate', 'builtin'):
                if key in known and known[key] != row:
                    raise ValueError(f'inconsistent existing candidate: {key}')
                known[key] = row
    for key in dependencies:
        if key in known or key in additions or any(
                key in group['modules'] for group in groups.values()):
            raise ValueError(f'{key}: dependency already exists in plan')
    known.update(dependencies)
    known.update(additions)
    reached = set()
    for group in groups.values():
        rows = group['modules']
        pending = collections.deque(k for k in additions if k in rows)
        visited = set()
        while pending:
            key = pending.popleft()
            if key in visited:
                continue
            visited.add(key)
            reached.add(key)
            if key not in known:
                raise ValueError(f'{key}: dependency has no verified candidate or builtin')
            row = known[key]
            if key not in additions and key in rows and rows[key]['status'] not in ('candidate', 'builtin'):
                raise ValueError(f'{key}: existing dependency is unresolved in this group')
            rows[key] = dict(row)
            pending.extend(row.get('depends', []))
        group['closure_counts'] = dict(collections.Counter(r['status'] for r in rows.values()))
    if dependencies.keys() - reached:
        raise ValueError(f'unused dependencies: {sorted(dependencies.keys() - reached)}')
    plan['flashable'] = False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--module', type=Path, action='append', required=True)
    parser.add_argument('--dependency-module', type=Path, action='append', default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    plan = json.loads(args.plan.read_text())
    additions = {}
    for path in args.module:
        key, row = inspect_module(path, plan['kernel_release'])
        if key in additions:
            parser.error(f'duplicate module: {key}')
        additions[key] = row
    dependencies = {}
    for path in args.dependency_module:
        key, row = inspect_module(path, plan['kernel_release'])
        if key in dependencies or key in additions:
            parser.error(f'duplicate module: {key}')
        dependencies[key] = row
    extend(plan, additions, dependencies)
    with args.output.open('x') as out:
        json.dump(plan, out, indent=2, ensure_ascii=False)
        out.write('\n')


if __name__ == '__main__':
    main()
