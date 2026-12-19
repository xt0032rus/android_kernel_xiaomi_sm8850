#!/usr/bin/env python3
"""Check module release and declared dependency names across build outputs.

This check cannot establish kernel ABI compatibility or successful device boot.
"""
import argparse
import collections
import json
from pathlib import Path
import subprocess
import graphlib
from module_inventory import built_modules


def normalize(name):
    return name.removesuffix('.ko').replace('-', '_')


def modinfo(path, field):
    return subprocess.run(['modinfo', '-F', field, str(path)], check=True,
                          capture_output=True, text=True).stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    builtins = {normalize(Path(line).name) for line in
                (args.kernel_out / 'modules.builtin').read_text().splitlines()}
    files = built_modules(args.kernel_out, args.external)
    names = collections.defaultdict(list)
    versions = collections.Counter()
    dependencies = {}
    mismatches = []
    for path in files:
        names[normalize(path.name)].append(str(path))
        magic = modinfo(path, 'vermagic').split()
        version = magic[0] if magic else 'UNKNOWN'
        versions[version] += 1
        if version != release:
            mismatches.append(str(path))
        dependencies[str(path)] = [normalize(n) for n in
                                  modinfo(path, 'depends').split(',') if n]
    missing = {path: [n for n in deps if n not in names and n not in builtins]
               for path, deps in dependencies.items()}
    missing = {path: deps for path, deps in missing.items() if deps}
    duplicates = {name: paths for name, paths in names.items() if len(paths) > 1}
    graph = {name: set() for name in names}
    for path, deps in dependencies.items():
        name = normalize(Path(path).name)
        graph[name].update(dep for dep in deps if dep in names)
    try:
        tuple(graphlib.TopologicalSorter(graph).static_order())
        cycle = []
    except graphlib.CycleError as exc:
        cycle = list(exc.args[1])
    report = {'scope': 'release and declared dependency names only',
              'kernel_release': release, 'versions': dict(versions),
              'release_mismatches': mismatches, 'missing_dependencies': missing,
              'duplicate_names': duplicates, 'dependency_cycle': cycle}
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'{len(files)} modules, {len(mismatches)} release mismatches, '
          f'{len(missing)} missing dependency lists, {len(duplicates)} duplicate names, '
          f'{len(cycle)} names in a dependency cycle')
    return int(bool(not files or mismatches or missing or duplicates or cycle))


if __name__ == '__main__':
    raise SystemExit(main())
