#!/usr/bin/env python3
"""Generate Canoe WLAN Kbuild and config from pinned DDK source selections."""
import argparse
import ast
from pathlib import Path
import re

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=Path)
parser.add_argument("chip", choices=("kiwi-v2", "wcn7750"))
args = parser.parse_args()
root = args.source
tree = ast.parse((root / "wlan_qcacld3_modules.bzl").read_text())
tables = {}
for item in tree.body:
    if isinstance(item, ast.Assign) and isinstance(item.targets[0], ast.Name):
        if item.targets[0].id in ("_fixed_srcs", "_conditional_srcs"):
            tables[item.targets[0].id] = ast.literal_eval(item.value)

def config(chip):
    path = root / "configs" / f"canoe_gki_{chip}_defconfig"
    return dict(line.split("=", 1) for line in path.read_text().splitlines()
                if line.startswith("CONFIG_") and "=" in line)

def sources(cfg):
    result = set(tables["_fixed_srcs"])
    for key, choices in tables["_conditional_srcs"].items():
        result.update(choices.get(cfg.get(key) == "y", []))
    return result

base = config("peach-v2")
target = config(args.chip)
removed = sources(base) - sources(target)
added = sources(target) - sources(base)
template = Path(__file__).with_name("wlan-canoe-peach.Kbuild").read_text()
name = "qca_cld3_" + args.chip.replace("-", "_")
template = template.replace("qca_cld3_peach_v2", name)
chipdir, apidir = ("kiwi", "kiwi/v2") if args.chip == "kiwi-v2" else ("wcn7750", "wcn7750/v1")
template = template.replace("api/hw/peach/v2", "api/hw/" + apidir)
template = template.replace("-I$(src)/cmn/hal/wifi3.0/peach", "-I$(src)/cmn/hal/wifi3.0/" + chipdir)
pattern = r"(?m)^" + name + r"-y := ([\s\S]*?)(?=\n\n)"
match = re.search(pattern, template)
if not match:
    raise ValueError("Missing module source list")
objects = re.findall(r"[\w./+-]+\.o", match.group(1))
removed_objects = {source[:-2] + ".o" for source in removed}
objects = [obj for obj in objects if obj not in removed_objects]
replacement = name + "-y := " + (" " + chr(92) + "\n\t").join(objects)
template = template[:match.start()] + replacement + template[match.end():]
marker = "\nquiet_cmd_canoe_features"
# The target kernel has CONFIG_SMP=y, inherited by the DDK build.
added.update(("cmn/qdf/linux/src/qdf_cpuhp.c", "cmn/qdf/src/qdf_cpuhp.c"))
extra = "".join("\n" + name + "-y += " + src[:-2] + ".o" for src in sorted(added))
assert marker in template
template = template.replace(marker, extra + "\n" + marker, 1)
(root / "Kbuild.canoe").write_text(template)
# Preserve module-local definitions used by the pinned peach build, including
# dependency flags supplied by the DDK outside the defconfig.
header = Path(__file__).with_name("wlan-canoe-peach-config.h").read_text()
for key in sorted(base.keys() | target.keys()):
    if base.get(key) == target.get(key):
        continue
    header = re.sub(r"(?m)^#ifndef " + re.escape(key) + r"\n#define " +
                    re.escape(key) + r" [^\n]+\n#endif\n", "", header)
    value = target.get(key)
    if value and value != "n":
        symbol = key + "_MODULE" if value == "m" else key
        value = "1" if value in ("y", "m") else value
        header += f"#ifndef {symbol}\n#define {symbol} {value}\n#endif\n"
out = root / "configs/canoe_config.h"
if out.read_text() != header:
    out.write_text(header)
