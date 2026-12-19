#!/usr/bin/env python3
"""Inventory missing ROM modules without treating absent DT aliases as proof of safety."""
import argparse
import collections
import json
from pathlib import Path
import subprocess


def normalize(name):
    return name.replace('-', '_')


def reverse_dependencies(dependencies):
    users = collections.defaultdict(set)
    for module, deps in dependencies.items():
        for dep in deps:
            users[normalize(dep)].add(normalize(module))
    return users


def source_index(root):
    paths = subprocess.check_output(
        ['git', '-C', str(root), 'ls-files', 'drivers', 'kernel'], text=True).splitlines()
    result = collections.defaultdict(list)
    for path in paths:
        if path.endswith('.c'):
            result[normalize(Path(path).stem)].append(path)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', required=True, type=Path)
    parser.add_argument('--dt-review', required=True, type=Path)
    parser.add_argument('--original-root', required=True, action='append', type=Path)
    parser.add_argument('--source-root', required=True, type=Path)
    parser.add_argument('--group', default='vendor_boot')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    plan = json.loads(args.plan.read_text())['groups'][args.group]['modules']
    dt = json.loads(args.dt_review.read_text())['groups'][args.group]
    originals = {}
    for root in args.original_root:
        for path in sorted(root.rglob('*.ko')):
            originals.setdefault(normalize(path.stem), path)
    deps = {}
    for name, path in originals.items():
        value = subprocess.check_output(['modinfo', '-F', 'depends', str(path)],
                                        text=True).strip()
        deps[name] = [normalize(x) for x in value.split(',') if x]
    users = reverse_dependencies(deps)
    sources = source_index(args.source_root)
    rows = {}
    for name, row in sorted(plan.items()):
        if row['status'] != 'missing':
            continue
        if name not in originals or name not in dt:
            raise ValueError(f'Missing original or DT review for {name}')
        rows[name] = {
            'enabled_dt_matches': dt[name]['enabled_dt_matches'],
            'original_depends': deps[name],
            'original_module_users': sorted(users[name]),
            'same_name_sources': sources[name],
        }
    result = {
        'scope': 'Original declared dependencies and enabled DT alias matches. '
                 'Same-name sources do not establish ABI compatibility. '
                 'No match does not establish that a module can be omitted.',
        'group': args.group, 'modules': rows,
    }
    args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')
    print(f'{args.group}: {len(rows)} missing, '
          f'{sum(bool(r["enabled_dt_matches"]) for r in rows.values())} DT matches')


if __name__ == '__main__':
    main()
