#!/usr/bin/env python3
"""Inspect Xiaomi T1 GPIO properties in flattened Myron device trees."""
import argparse
import hashlib
import json
from pathlib import Path
import struct


def parse_fdt(data):
    if len(data) < 40:
        raise ValueError('truncated FDT header')
    magic, total, start, strings, _, version, _, _, string_size, struct_size = struct.unpack_from(
        '>10I', data)
    if magic != 0xd00dfeed or version < 17 or total > len(data):
        raise ValueError('invalid FDT header')
    if start + struct_size > total or strings + string_size > total:
        raise ValueError('invalid FDT block bounds')
    end = start + struct_size
    table = data[strings:strings + string_size]

    def cstring(buf, pos, limit=None):
        stop = buf.find(b'\0', pos, len(buf) if limit is None else limit)
        if pos < 0 or stop < 0:
            raise ValueError('unterminated FDT string')
        return buf[pos:stop].decode('ascii'), stop + 1

    nodes, stack = {}, []
    pos = start
    while pos + 4 <= end:
        token = struct.unpack_from('>I', data, pos)[0]
        pos += 4
        if token == 1:
            name, pos = cstring(data, pos, end)
            pos = (pos + 3) & ~3
            if not stack and name:
                raise ValueError('invalid root node')
            path = (stack[-1].rstrip('/') + '/' + name) if stack else '/'
            if path in nodes:
                raise ValueError('duplicate FDT node')
            nodes[path] = {}
            stack.append(path)
        elif token == 2:
            if not stack:
                raise ValueError('unbalanced FDT nodes')
            stack.pop()
        elif token == 3:
            if not stack or pos + 8 > end:
                raise ValueError('invalid FDT property')
            size, offset = struct.unpack_from('>II', data, pos)
            pos += 8
            if pos + size > end:
                raise ValueError('truncated FDT property')
            name, _ = cstring(table, offset)
            if name in nodes[stack[-1]]:
                raise ValueError('duplicate FDT property')
            nodes[stack[-1]][name] = data[pos:pos + size]
            pos = (pos + size + 3) & ~3
        elif token == 4:
            continue
        elif token == 9:
            if stack:
                raise ValueError('unclosed FDT nodes')
            return nodes
        else:
            raise ValueError(f'unknown FDT token {token}')
    raise ValueError('missing FDT end')


def cells(raw):
    if len(raw) % 4:
        raise ValueError('property is not a cell array')
    return list(struct.unpack('>' + 'I' * (len(raw) // 4), raw))


def enabled(nodes, path):
    while True:
        status = nodes[path].get('status', b'okay\0').rstrip(b'\0')
        if status not in (b'okay', b'ok'):
            return False
        if path == '/':
            return True
        path = path.rsplit('/', 1)[0] or '/'


def inspect(data):
    nodes = parse_fdt(data)
    phandles = {}
    for path, props in nodes.items():
        raw = props.get('phandle', props.get('linux,phandle'))
        if raw is not None:
            value = cells(raw)
            if len(value) != 1 or value[0] in phandles:
                raise ValueError('invalid or duplicate phandle')
            phandles[value[0]] = path
    result = []
    for path, props in nodes.items():
        if b'mdm,mi_t1_chip' not in props.get('compatible', b'').split(b'\0'):
            continue
        count = cells(props['gpio-count']) if 'gpio-count' in props else None
        first = cells(props['first-gpio']) if 'first-gpio' in props else None
        if (count is not None and len(count) != 1) or (first is not None and len(first) != 1):
            raise ValueError('invalid GPIO count or first-gpio')
        n = count[0] if count else None
        names = ([f'mi-t1-gpio-{i}' for i in range(1, min(n, 100) + 1)]
                 if n is not None else
                 ['gpio-satellite-ctl', 'gpio-wwan-wlan-1', 'gpio-wwan-wlan-2', 'gpio-qm13111'])
        gpios, issues = {}, []
        if n is not None and not 1 <= n < 20:
            issues.append('count outside vendor driver limit')
        for name in names:
            value = cells(props[name]) if name in props else []
            controller = phandles.get(value[0]) if value else None
            expected = cells(nodes[controller].get('#gpio-cells', b'')) if controller else []
            if not controller or len(expected) != 1 or len(value) != 1 + expected[0]:
                issues.append(f'invalid GPIO specifier: {name}')
            gpios[name] = {'controller': controller, 'arguments': value[1:]}
        result.append({'path': path, 'enabled': enabled(nodes, path), 'gpio_count': n,
                       'first_gpio': first[0] if first else None,
                       'clock_names': props.get('clock-names', b'').rstrip(b'\0').decode('ascii').split('\0')
                                      if 'clock-names' in props else [],
                       'gpios': gpios, 'issues': issues})
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dtbs', type=Path, nargs='+')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    report = {}
    for path in args.dtbs:
        if path.name in report:
            parser.error('duplicate DTB filename')
        data = path.read_bytes()
        report[path.name] = {'sha256': hashlib.sha256(data).hexdigest(), 'nodes': inspect(data)}
    with args.output.open('x') as out:
        json.dump({'scope': 'DT properties only. GPIO electrical behavior is untested.',
                   'dtbs': report}, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
