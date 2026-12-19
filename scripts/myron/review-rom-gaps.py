#!/usr/bin/env python3
"""Annotate missing ROM modules with matching enabled DT aliases."""
import argparse
import ctypes as c
import fnmatch
import json
from pathlib import Path
import subprocess


def dt_modaliases(directory):
    lib = c.CDLL('libfdt.so.1')
    lib.fdt_next_node.argtypes = [c.c_void_p, c.c_int, c.POINTER(c.c_int)]
    lib.fdt_getprop.argtypes = [c.c_void_p, c.c_int, c.c_char_p, c.POINTER(c.c_int)]
    lib.fdt_getprop.restype = c.c_void_p
    lib.fdt_get_name.argtypes = [c.c_void_p, c.c_int, c.POINTER(c.c_int)]
    lib.fdt_get_name.restype = c.c_char_p
    aliases = {}
    files = sorted(directory.glob('merged-*.dtb'))
    if not files:
        raise ValueError('No merged DTBs found')
    for file in files:
        buf = c.create_string_buffer(file.read_bytes())

        def prop(offset, key):
            size = c.c_int()
            ptr = lib.fdt_getprop(buf, offset, key.encode(), c.byref(size))
            return c.string_at(ptr, size.value).rstrip(b'\0').decode(errors='replace') if ptr and size.value > 0 else ''

        depth, offset, enabled = c.c_int(-1), -1, []
        while True:
            offset = lib.fdt_next_node(buf, offset, c.byref(depth))
            if offset < 0 or depth.value < 0:
                break
            d = depth.value
            enabled = enabled[:d]
            status = prop(offset, 'status')
            enabled.append((not enabled or enabled[-1]) and status in ('', 'okay', 'ok'))
            if not enabled[-1]:
                continue
            compatible = prop(offset, 'compatible').split('\0')
            if not compatible[0]:
                continue
            node = lib.fdt_get_name(buf, offset, None).decode(errors='replace').split('@')[0]
            dtype = prop(offset, 'device_type') or '(null)'
            alias = 'of:N' + node + 'T' + dtype + ''.join('C' + x for x in compatible)
            aliases.setdefault(alias, set()).add(file.name)
    return aliases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--dt-directory', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    plan = json.loads(args.plan.read_text())
    aliases = dt_modaliases(args.dt_directory)
    cache = {}
    result = {'scope': 'DT alias matches are heuristic; absence does not prove a module is unnecessary',
              'groups': {}}
    for group, data in plan['groups'].items():
        gaps = {}
        for key, row in data['modules'].items():
            if row['status'] != 'missing':
                continue
            path = row.get('original_path')
            if path and path not in cache:
                output = subprocess.run(['modinfo', '-F', 'alias', path], check=True,
                                        capture_output=True, text=True).stdout
                patterns = [a for a in output.splitlines() if a.startswith('of:')]
                cache[path] = {alias: sorted(boards) for alias, boards in aliases.items()
                               if any(fnmatch.fnmatchcase(alias, p) for p in patterns)}
            gaps[key] = {'listed': any(Path(x).name.removesuffix('.ko').replace('-', '_') == key
                                       for x in data['load_list']),
                         'original_path': path, 'enabled_dt_matches': cache.get(path, {}),
                         'original_depends': row.get('original_depends', [])}
        result['groups'][group] = gaps
        print(group, 'missing', len(gaps), 'with DT match',
              sum(bool(g['enabled_dt_matches']) for g in gaps.values()))
    args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')


if __name__ == '__main__':
    main()
