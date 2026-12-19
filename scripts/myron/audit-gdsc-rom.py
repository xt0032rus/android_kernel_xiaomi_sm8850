#!/usr/bin/env python3
"""Inspect GDSC binding and actual symbol users in extracted ROM modules."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent / 'dt-source'))
from source_dt import fdt


def nm(tool, path, *args):
    return subprocess.check_output([tool, *args, str(path)], text=True)


def exported(symbols, globals_):
    defined = {line.split()[-1] for line in globals_.splitlines() if line.split()}
    return {line.split()[-1][len('__ksymtab_'):]
            for line in symbols.splitlines()
            if line.split() and line.split()[-1].startswith('__ksymtab_')
            and line.split()[-1][len('__ksymtab_'):] in defined}


def undefined(symbols):
    return {line.split()[-1] for line in symbols.splitlines() if line.split()}


def audit(provider, dtbs, roots, tool):
    exports = exported(nm(tool, provider, '-a'), nm(tool, provider, '-g', '--defined-only'))
    if not exports:
        raise ValueError('Provider has no kernel exports')
    trees = {}
    for dtb in sorted(dtbs):
        nodes = fdt(dtb.read_bytes())
        trees[str(dtb)] = sorted(path for path, props in nodes.items()
                                 if b'qcom,gdsc' in props.get('compatible', b'').split(b'\0'))
    users = {}
    seen = set()
    needles = [symbol.encode() for symbol in exports]
    for root in roots:
        for path in sorted(root.rglob('*.ko')):
            data = path.read_bytes()
            if not any(n in data for n in needles):
                continue
            digest = hashlib.sha256(data).hexdigest()
            if digest in seen:
                continue
            seen.add(digest)
            if path.resolve() == provider.resolve():
                continue
            matches = exports & undefined(nm(tool, path, '-u'))
            if matches:
                users[str(path)] = sorted(matches)
    return {'provider': str(provider), 'exports': sorted(exports),
            'dtb_matching_nodes': trees, 'symbol_users': users,
            'limitations': ['DTB inputs may omit runtime overlays',
                            'Symbol references do not establish runtime call paths',
                            'No hardware behavior was tested']}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--provider', required=True, type=Path)
    parser.add_argument('--dtb', required=True, action='append', type=Path)
    parser.add_argument('--module-root', required=True, action='append', type=Path)
    parser.add_argument('--nm', default='nm')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    result = json.dumps(audit(args.provider, args.dtb, args.module_root, args.nm),
                        indent=2, ensure_ascii=False) + '\n'
    if args.output:
        args.output.write_text(result)
    else:
        print(result, end='')


if __name__ == '__main__':
    main()
