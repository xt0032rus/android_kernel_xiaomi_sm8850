#!/usr/bin/env python3
"""Compare a Myron module-list JSON with built modules and built-in entries."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--extra", type=Path, action="append", default=[])
    parser.add_argument("--lists", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    release = (args.out / "include/config/kernel.release").read_text().strip()
    builtins = {Path(p).name for p in (args.out / "modules.builtin").read_text().splitlines()}
    modules = defaultdict(list)
    for root in [args.out, *args.extra]:
        for path in root.rglob("*.ko"):
            modules[path.name].append(path)
    lists = json.loads(args.lists.read_text())
    report = {"kernel_release": release, "device_tested": False, "groups": {}}
    ok = True
    for group, rows in lists.items():
        results = []
        for row in rows:
            name = row["module"]
            paths = modules.get(name, [])
            item = {"module": name}
            if name in builtins:
                item["status"] = "builtin"
            elif not paths:
                item["status"] = "missing"
            elif len(paths) != 1:
                item.update(status="ambiguous", paths=[str(p) for p in paths])
            else:
                result = subprocess.run(["modinfo", "-F", "vermagic", str(paths[0])],
                                        capture_output=True, text=True)
                magic = result.stdout.strip()
                item.update(path=str(paths[0]), vermagic=magic)
                item["status"] = ("module" if result.returncode == 0 and
                                  magic.split()[:1] == [release] else "vermagic_mismatch")
            ok &= item["status"] in ("builtin", "module")
            results.append(item)
        report["groups"][group] = results
        counts = defaultdict(int)
        for item in results:
            counts[item["status"]] += 1
        print(group, dict(counts))
    report["complete"] = bool(ok)
    args.report.write_text(json.dumps(report, indent=2) + "\n")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
