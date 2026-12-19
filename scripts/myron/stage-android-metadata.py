#!/usr/bin/env python3
"""Build a review layout with Android-style flat modules and depmod metadata.

This is not a partition image. Incomplete layouts require explicit opt-in.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location('stage', Path(__file__).with_name('stage-rom-modules.py'))
stage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage)

PARTS = ('system', 'vendor', 'vendor_boot')
MOUNT = {'system': 'system_dlkm', 'vendor': 'vendor_dlkm', 'vendor_boot': ''}


def absolute_dep_paths(text):
    """Apply the Android Makefile's path prefix to each dependency token."""
    return re.sub(r'(?<!\S)([^:\s]*lib/modules/[^:\s]+)', r'/\1', text)


def candidates(group):
    return {key for key, row in group['modules'].items() if row['status'] == 'candidate'}


def load_names(group, selected, filenames):
    return [filenames[key] for entry in group['load_list']
            if (key := stage.module_name(entry)) in selected]


def check_dependencies(output, groups, selected):
    """Check text paths and declared hard dependencies in the review layout."""
    roots = {'system_dlkm': output / 'system', 'vendor_dlkm': output / 'vendor'}
    for part in PARTS:
        rows = dict(groups[part]['modules'])
        if part == 'vendor_boot':
            rows.update(groups['recovery']['modules'])
        deps = {}
        path = output / part / 'lib/modules/modules.dep'
        for line in path.read_text().splitlines():
            owner, values = line.split(':', 1)
            for token in [owner, *values.split()]:
                p = Path(token)
                if not p.is_absolute() or '..' in p.parts:
                    raise ValueError(f'invalid dependency path: {token}')
                root = roots.get(p.parts[1], output / 'vendor_boot')
                tail = p.parts[2:] if p.parts[1] in roots else p.parts[1:]
                if not root.joinpath(*tail).is_file():
                    raise ValueError(f'missing dependency file: {token}')
            deps[stage.module_name(owner)] = {stage.module_name(v) for v in values.split()}
        available = selected[part] | (selected['system'] if part == 'vendor' else set())
        for key in selected[part]:
            if key not in deps:
                raise ValueError(f'{part}: missing depmod entry for {key}')
            expected = set(rows[key].get('depends', [])) & available
            if expected - deps[key]:
                raise ValueError(f'{part}: {key} missing edges {expected - deps[key]}')


def depmod_layout(depmod, kernel_out, work, part, selected, extras, filenames, signed, dest):
    """Match the ROM Makefile's separate depmod run and absolute text paths."""
    root = work / part
    modules = root / 'lib/modules/0.0'
    modules.mkdir(parents=True)
    order = []
    for group, keys in [(part, selected), *extras]:
        target = modules / MOUNT[group] / 'lib/modules'
        target.mkdir(parents=True, exist_ok=True)
        for key in sorted(keys):
            shutil.copy2(signed[key], target / filenames[key])
            order.append((target / filenames[key]).relative_to(modules).as_posix())
    (modules / 'modules.order').write_text(''.join(p + '\n' for p in order))
    for name in ('modules.builtin', 'modules.builtin.modinfo'):
        shutil.copy2(kernel_out / name, modules / name)
    result = subprocess.run([str(depmod), '-b', str(root), '0.0'], check=True,
                            capture_output=True, text=True)
    dest.mkdir(parents=True)
    for key in sorted(selected):
        shutil.copy2(signed[key], dest / filenames[key])
    for name in ('modules.dep', 'modules.alias', 'modules.softdep'):
        text = (modules / name).read_text()
        if name == 'modules.dep':
            # Android's Makefile prefixes each path with a slash.
            text = absolute_dep_paths(text)
        (dest / name).write_text(text)
    return result.stderr.replace(str(root), '<staging>').splitlines()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--signed', type=Path, required=True)
    parser.add_argument('--strip-tool', type=Path,
                        help='reproduce Android strip-debug before verifying signed payloads')
    parser.add_argument('--depmod', type=Path, required=True)
    parser.add_argument('--blocklist', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--allow-incomplete', action='store_true')
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.signed.resolve()):
        parser.error('output must be a new directory outside the signed input')
    plan = json.loads(args.plan.read_text())
    release = (args.kernel_out / 'include/config/kernel.release').read_text().strip()
    if plan['kernel_release'] != release or not release.startswith('6.18.'):
        parser.error('kernel release mismatch')
    groups = plan['groups']
    missing = {group: {k: v['status'] for k, v in rows['modules'].items()
                       if v['status'] not in ('candidate', 'builtin')}
               for group, rows in groups.items()}
    if any(missing.values()) and not args.allow_incomplete:
        parser.error('unresolved modules; use --allow-incomplete for review')
    selected = {'system': candidates(groups['system']),
                'vendor': candidates(groups['vendor']),
                'vendor_boot': candidates(groups['vendor_boot']) | candidates(groups['recovery'])}
    # Vendor can resolve system dependencies through the extra system tree,
    # as in build-image-kernel-modules-depmod. Explicit vendor entries remain.
    vendor_direct = {stage.module_name(p) for p in groups['vendor']['load_list']}
    selected['vendor'] -= selected['system'] - vendor_direct
    signed, filenames = {}, {}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.android-meta-') as tmp:
        tmp = Path(tmp)
        cert = tmp / 'cert.pem'
        subprocess.run(['openssl', 'x509', '-inform', 'DER', '-in',
                        str(args.kernel_out / 'certs/signing_key.x509'),
                        '-out', str(cert)], check=True)
        for group in groups.values():
            for key, row in group['modules'].items():
                if row['status'] != 'candidate':
                    continue
                unsigned = Path(row['path'])
                if key in signed:
                    if filenames[key] != unsigned.name:
                        raise ValueError(f'{key}: inconsistent candidate')
                    continue
                if stage.module_name(unsigned) != key:
                    raise ValueError(f'{key}: inconsistent filename')
                source = args.signed / unsigned.name
                payload = unsigned
                if args.strip_tool:
                    payload = tmp / 'stripped.ko'
                    subprocess.run([str(args.strip_tool), '--strip-debug', '-o',
                                    str(payload), str(unsigned)], check=True)
                stage.verify_signed(source, payload, cert, tmp)
                signed[key], filenames[key] = source, source.name
        output = tmp / 'output'
        warnings = {}
        for part in PARTS:
            dest = output / (part if part != 'system' else 'system') / 'lib/modules'
            extras = [('system', selected['system'] - selected[part])] if part == 'vendor' else []
            warnings[part] = depmod_layout(args.depmod, args.kernel_out, tmp, part, selected[part],
                                           extras, filenames, signed, dest)
            (dest / 'modules.load').write_text(''.join(n + '\n' for n in
                load_names(groups[part], selected[part], filenames)))
            if part == 'vendor_boot':
                (dest / 'modules.load.recovery').write_text(''.join(n + '\n' for n in
                    load_names(groups['recovery'], selected[part], filenames)))
            if part != 'system':
                shutil.copy2(args.blocklist, dest / 'modules.blocklist')
        check_dependencies(output, groups, selected)
        (output / 'report.json').write_text(json.dumps({
            'kernel_release': release, 'flashable': False,
            'scope': 'Review only. Placement includes recovery candidates in vendor_boot. '
                     'No images, AVB or device validation.',
            'module_counts': {k: len(v) for k, v in selected.items()},
            'depmod_diagnostics': warnings,
            'unresolved': missing,
        }, indent=2) + '\n')
        output.rename(args.output)
    print('Android-style metadata generated for review. No partition images created.')


if __name__ == '__main__':
    main()
