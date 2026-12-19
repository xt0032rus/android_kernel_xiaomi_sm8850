#!/usr/bin/env python3
"""Compare module import CRCs against exports of the selected build."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import subprocess

from module_inventory import built_modules


def module_name(path):
    return Path(path).name.removesuffix('.ko').replace('-', '_')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--external', type=Path, action='append', default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    modules = built_modules(args.kernel_out, args.external)
    names = {module_name(p) for p in modules}
    symvers = [args.kernel_out / 'Module.symvers']
    for root in args.external:
        symvers.extend(sorted(root.rglob('Module.symvers')))
    exports = defaultdict(set)
    for path in symvers:
        for line in path.read_text().splitlines():
            fields = line.split()
            if len(fields) < 3:
                continue
            crc, symbol, provider = fields[:3]
            provider = module_name(provider)
            # Ignore exports from modules outside the selected Kbuild inventory.
            if provider == 'vmlinux' or provider in names:
                exports[symbol].add((int(crc, 16), provider))
    problems = []
    checked = 0
    for module in modules:
        result = subprocess.run(['modprobe', '--dump-modversions', str(module)],
                                check=True, capture_output=True, text=True)
        for line in result.stdout.splitlines():
            crc, symbol = line.split()
            checked += 1
            providers = exports.get(symbol, set())
            if len(providers) != 1 or next(iter(providers))[0] != int(crc, 16):
                problems.append({'module': str(module), 'symbol': symbol,
                                 'import_crc': crc, 'exports': [
                                     {'crc': hex(c), 'provider': p}
                                     for c, p in sorted(providers)]})
    duplicates = {symbol: [{'crc': hex(c), 'provider': p} for c, p in sorted(items)]
                  for symbol, items in exports.items() if len(items) > 1}
    report = {'scope': 'symbol CRCs and duplicate exports; does not establish runtime ABI',
              'modules': len(modules), 'imports_checked': checked,
              'problems': problems, 'duplicate_exports': duplicates}
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'{len(modules)} modules, {checked} imports, '
          f'{len(problems)} import problems, {len(duplicates)} duplicate exports')
    if problems or duplicates:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
