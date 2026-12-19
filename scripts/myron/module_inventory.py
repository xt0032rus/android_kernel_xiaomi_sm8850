"""Enumerate modules recorded in Kbuild's modules.order files."""
from pathlib import Path


def built_modules(kernel_out, external):
    orders = [kernel_out / 'modules.order']
    for root in external:
        orders.extend(sorted(root.rglob('modules.order')))
    modules = set()
    for order in orders:
        for line in order.read_text().splitlines():
            if not line.strip():
                continue
            path = Path(line.strip())
            if not path.is_absolute():
                path = order.parent / path
            path = path.with_suffix('.ko')
            if not path.is_file():
                raise FileNotFoundError(f'{order}: missing {path}')
            modules.add(path.resolve())
    return sorted(modules)
