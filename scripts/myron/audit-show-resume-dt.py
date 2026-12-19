#!/usr/bin/env python3
"""Check that Myron resume diagnostics map the GIC distributor in merged DTBs."""
import argparse
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).parent / 'dt-source'))
from source_dt import cells, fdt


def enabled(nodes, path):
    while True:
        if nodes[path].get('status', b'okay').rstrip(b'\0') not in (b'ok', b'okay'):
            return False
        if path == '/':
            return True
        path = path.rsplit('/', 1)[0] or '/'


def inspect(nodes):
    def matching(compatible):
        return [path for path, props in nodes.items()
                if compatible in props.get('compatible', b'').split(b'\0')
                and enabled(nodes, path)]

    sources = matching(b'qcom,show-resume-irqs')
    if len(sources) != 1:
        raise ValueError(f'expected one enabled diagnostic node, found {len(sources)}')
    source = sources[0]
    parent = source.rsplit('/', 1)[0] or '/'
    ac = cells(nodes[parent].get('#address-cells', b''))
    sc = cells(nodes[parent].get('#size-cells', b''))
    if len(ac) != 1 or len(sc) != 1 or ac[0] not in (1, 2) or sc[0] not in (1, 2):
        raise ValueError('unsupported parent address/size encoding')

    def first_reg(path):
        values = cells(nodes[path].get('reg', b''))
        width = ac[0] + sc[0]
        if len(values) < width or len(values) % width:
            raise ValueError(f'invalid reg at {path}')

        def number(parts):
            value = 0
            for part in parts:
                value = (value << 32) | part
            return value

        return number(values[:ac[0]]), number(values[ac[0]:width])

    address, size = first_reg(source)
    if size < 0x280:
        raise ValueError('diagnostic region too small for GIC distributor registers')
    matches = []
    for path in matching(b'arm,gic-v3'):
        if (path.rsplit('/', 1)[0] or '/') == parent:
            gic_address, gic_size = first_reg(path)
            if address == gic_address and size <= gic_size:
                matches.append(path)
    if len(matches) != 1:
        raise ValueError('diagnostic region does not uniquely match a sibling GIC distributor')
    return {'diagnostic': source, 'gic': matches[0], 'address': hex(address), 'size': hex(size)}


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
        report[path.name] = {'sha256': hashlib.sha256(data).hexdigest(),
                             'mapping': inspect(fdt(data))}
    with args.output.open('x') as out:
        json.dump({'scope': 'Sibling DT address comparison only. Hardware access is untested.',
                   'dtbs': report}, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
