#!/usr/bin/env python3
"""Check Myron VA minidump's reserved-memory references in merged DTBs."""
import argparse
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).parent / "dt-source"))
from source_dt import cells, fdt


def enabled(nodes, path):
    while True:
        if nodes[path].get("status", b"okay").rstrip(b"\0") not in (b"ok", b"okay"):
            return False
        if path == "/":
            return True
        path = path.rsplit("/", 1)[0] or "/"


def inspect(nodes):
    sources = [path for path, props in nodes.items()
               if b"qcom,va-minidump" in props.get("compatible", b"").split(b"\0")
               and enabled(nodes, path)]
    if len(sources) != 1:
        raise ValueError(f"expected one enabled VA minidump node, found {len(sources)}")
    source = sources[0]
    refs = cells(nodes[source].get("memory-region", b""))
    if len(refs) != 1:
        raise ValueError("expected one memory-region phandle")
    matches = [path for path, props in nodes.items()
               if cells(props.get("phandle", props.get("linux,phandle", b""))) == refs]
    if len(matches) != 1:
        raise ValueError("memory-region does not resolve uniquely")
    region = matches[0]
    props = nodes[region]
    if not region.startswith("/reserved-memory/") or not enabled(nodes, region):
        raise ValueError("memory-region is not enabled reserved memory")
    if b"shared-dma-pool" not in props.get("compatible", b"").split(b"\0") or "reusable" not in props:
        raise ValueError("expected reusable shared DMA pool")
    size_cells = cells(props.get("size", b""))
    size = 0
    for value in size_cells:
        size = (size << 32) | value
    if not size or size > 0xffffffff or size % 4096:
        raise ValueError("invalid or unaligned pool size")
    return {"node": source, "region": region, "size_bytes": size}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtbs", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    report = {}
    for path in args.dtbs:
        if path.name in report:
            parser.error("duplicate DTB filename")
        data = path.read_bytes()
        report[path.name] = {"sha256": hashlib.sha256(data).hexdigest(),
                             "mapping": inspect(fdt(data))}
    with args.output.open("x") as out:
        json.dump({"scope": "DT structure only. DMA allocation and firmware are untested.",
                   "dtbs": report}, out, indent=2)
        out.write("\n")


if __name__ == "__main__":
    main()
