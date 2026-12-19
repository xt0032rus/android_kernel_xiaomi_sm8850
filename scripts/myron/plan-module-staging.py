#!/usr/bin/env python3
"""Stage a partial Myron module set for inspection. Never produces flash images."""
import argparse
import collections
import graphlib
import json
from pathlib import Path
import shutil
import subprocess

from module_inventory import built_modules

PARTS = ('ramdisk', 'vendor_dlkm', 'system_dlkm')


def name(path):
    return Path(path).name.removesuffix('.ko').replace('-', '_')


def info(path, field):
    return subprocess.run(['modinfo', '-F', field, str(path)], check=True,
                          capture_output=True, text=True).stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--base-inspect', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True,
                        help='New directory for partial modules and report')
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output directory already exists')
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    builtin = {name(p) for p in (args.kernel_out / 'modules.builtin').read_text().splitlines()}
    files = {}
    for path in built_modules(args.kernel_out, args.external):
        key = name(path)
        if key in files:
            raise SystemExit(f'Duplicate module: {key}')
        if info(path, 'vermagic').split()[:1] != [release]:
            raise SystemExit(f'Unexpected release: {path}')
        files[key] = path

    roots = {}
    original = {}
    for index, part in enumerate(PARTS):
        root = args.base_inspect / part
        lists = list(root.rglob('modules.load'))
        if len(lists) != 1:
            raise SystemExit(f'{part}: expected one modules.load')
        roots[part] = [line.strip() for line in lists[0].read_text().splitlines()
                       if line.strip() and not line.lstrip().startswith('#')]
        # Extracted trees can contain copies of other partitions. Use the
        # partition's load list to determine the intended initial placement.
        for entry in roots[part]:
            key = name(entry)
            original[key] = min(index, original.get(key, index))

    placement = {}
    queue = collections.deque()

    def assign(key, index):
        if key in builtin or key not in files:
            return
        index = min(index, original.get(key, index))
        if key not in placement or index < placement[key]:
            placement[key] = index
            queue.append(key)

    missing = {}
    for index, part in enumerate(PARTS):
        missing[part] = [entry for entry in roots[part]
                         if name(entry) not in builtin and name(entry) not in files]
        for entry in roots[part]:
            assign(name(entry), index)

    deps = {}
    softdeps = {}
    while queue:
        key = queue.popleft()
        if key not in deps:
            deps[key] = [name(n) for n in info(files[key], 'depends').split(',') if n]
            softdeps[key] = info(files[key], 'softdep')
        for dep in deps[key]:
            if dep not in builtin and dep not in files:
                raise SystemExit(f'{key}: unavailable dependency {dep}')
            assign(dep, placement[key])

    graph = {key: set(dep for dep in deps[key] if dep in placement) for key in placement}
    order = list(graphlib.TopologicalSorter(graph).static_order())
    args.output.mkdir(parents=True)
    for index, part in enumerate(PARTS):
        dest = args.output / part / 'lib/modules' / release
        extra = dest / 'extra/myron'
        extra.mkdir(parents=True)
        selected = [key for key in order if placement[key] == index]
        for key in selected:
            shutil.copy2(files[key], extra / files[key].name)
        (dest / 'modules.load').write_text(''.join(
            f'extra/myron/{files[key].name}\n' for key in selected))
    report = {
        'scope': 'partial staging only; metadata, ABI, boot and AVB unverified',
        'kernel_release': release,
        'missing_original_load_entries': missing,
        'placement': {key: PARTS[index] for key, index in placement.items()},
        'softdeps_for_review': {key: value for key, value in softdeps.items() if value},
        'flashable': False,
    }
    (args.output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    for index, part in enumerate(PARTS):
        print(f'{part}: {sum(v == index for v in placement.values())} staged, '
              f'{len(missing[part])} missing original load entries')
    print('Partial staging only. No partition images were generated.')


if __name__ == '__main__':
    main()
