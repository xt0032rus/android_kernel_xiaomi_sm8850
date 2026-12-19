#!/usr/bin/env python3
"""Compare review images with ROM AVB descriptors and dynamic group limits."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess


def logical_size(path):
    with path.open('rb') as f:
        header = f.read(28)
    if len(header) >= 4 and struct.unpack_from('<I', header)[0] == 0xed26ff3a:
        if len(header) != 28:
            raise ValueError(f'truncated sparse header: {path}')
        _, major, _, file_header, chunk_header, block, blocks, _, _ = struct.unpack(
            '<IHHHHIIII', header)
        if major != 1 or file_header < 28 or chunk_header < 12 or not block or block % 4:
            raise ValueError(f'invalid sparse header: {path}')
        return block * blocks
    return path.stat().st_size


def descriptors(info):
    result = {}
    blocks = re.split(r'^    (Hash|Hashtree|Chain Partition) descriptor:\s*$', info, flags=re.M)
    for i in range(1, len(blocks), 2):
        fields = {}
        for line in blocks[i + 1].splitlines():
            match = re.match(r'^      ([^:]+):\s*(.*?)\s*$', line)
            if match:
                fields[match[1]] = match[2]
            elif line.startswith('    ') and not line.startswith('      '):
                break
        name = fields.get('Partition Name')
        if not name or name in result:
            raise ValueError('missing or duplicate partition descriptor')
        result[name] = (blocks[i], fields)
    return result


def info(avbtool, path):
    return subprocess.check_output([str(avbtool), 'info_image', '--image', str(path)], text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--product', type=Path, required=True)
    parser.add_argument('--avbtool', type=Path, required=True)
    parser.add_argument('--vbmeta-dir', type=Path, help='updated parent metadata directory')
    parser.add_argument('--misc-info', type=Path, help='ROM misc_info.txt, if outside product')
    parser.add_argument('--replacement', action='append', default=[], metavar='NAME=PATH')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output must be a new file')
    replacements = {}
    for value in args.replacement:
        name, sep, path = value.partition('=')
        if not sep or not re.fullmatch(r'[a-z0-9_]+', name) or name in replacements:
            parser.error('invalid or duplicate replacement')
        replacements[name] = Path(path)
    config = dict(line.split('=', 1) for line in
                  (args.misc_info or args.product / 'misc_info.txt').read_text().splitlines() if '=' in line)
    groups = {}
    for group in config['super_partition_groups'].split():
        members = config[f'super_{group}_partition_list'].split()
        maximum = int(config[f'super_{group}_group_size'])
        sizes = {name: logical_size(replacements.get(name, args.product / (name + '.img')))
                 for name in members}
        groups[group] = {'maximum_bytes': maximum, 'image_bytes': sizes,
                         'remaining_bytes': maximum - sum(sizes.values())}
    parents = args.vbmeta_dir or args.product
    root = descriptors(info(args.avbtool, parents / 'vbmeta.img'))
    system = descriptors(info(args.avbtool, parents / 'vbmeta_system.img'))
    if root.keys() & system.keys():
        raise ValueError('duplicate partition descriptors across vbmeta images')
    comparisons = {}
    for name, path in replacements.items():
        parent = 'vbmeta' if name in root else 'vbmeta_system' if name in system else None
        if parent is None:
            comparisons[name] = {'parent': None, 'status': 'descriptor missing'}
            continue
        kind, fields = (root if parent == 'vbmeta' else system)[name]
        image_info = info(args.avbtool, path)
        image_desc = descriptors(image_info)
        if kind == 'Chain Partition':
            key = re.search(r'^Public key \(sha1\):\s*([0-9a-f]+)$', image_info, re.M)
            comparisons[name] = {
                'parent': parent, 'descriptor_type': kind,
                'public_key_matches': bool(key and key[1] == fields.get('Public key (sha1)')),
                'chain_rollback_location': fields.get('Rollback Index Location'),
                'scope': 'Public key comparison only. Device rollback state is unknown.'}
        else:
            candidate = image_desc.get(name)
            matches = bool(candidate and candidate[0] == kind and candidate[1] == fields)
            comparisons[name] = {'parent': parent, 'descriptor_type': kind,
                                 ('matches_parent_descriptor' if args.vbmeta_dir else 'matches_original_descriptor'): matches}
    result = {'flashable': False, 'groups': groups, 'avb': comparisons,
              'scope': 'Image sizes only. Actual super allocation, vbmeta trust and device boot remain unverified.'}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('x') as out:
        json.dump(result, out, indent=2)
        out.write('\n')


if __name__ == '__main__':
    main()
