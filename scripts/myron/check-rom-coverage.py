#!/usr/bin/env python3
"""Check coverage of the original missing ROM entries in the review plan."""
import argparse
import collections
import json
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('plan', type=Path)
    args = parser.parse_args()
    plan = json.loads(args.plan.read_text())
    for group, expected in (('vendor', 107), ('recovery', 80)):
        keys = plan['baseline']['missing'][group]
        if len(keys) != expected or len(set(keys)) != expected:
            raise ValueError(f'{group}: invalid baseline')
        rows = plan['groups'][group]['modules']
        counts = collections.Counter(rows.get(k, {}).get('status', 'absent') for k in keys)
        print(group, dict(counts))
        if set(counts) - {'candidate', 'builtin'}:
            raise ValueError(f'{group}: incomplete coverage')
    for group, data in plan['groups'].items():
        rows = data['modules']
        for key, row in rows.items():
            if row['status'] not in ('candidate', 'builtin'):
                raise ValueError(f'{group}: unresolved {key}')
            if any(dep not in rows for dep in row.get('depends', [])):
                raise ValueError(f'{group}: incomplete dependencies for {key}')
    if plan['flashable']:
        raise ValueError('review plan must not claim flashability')


if __name__ == '__main__':
    main()
