#!/usr/bin/env python3
"""Map the legacy Myron GENI HS module to an experimental built-in driver."""
import argparse
import fnmatch
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).parent / "dt-source"))
from source_dt import fdt


def enabled(nodes, path):
    while True:
        if nodes[path].get("status", b"okay").rstrip(b"\0") not in (b"ok", b"okay"):
            return False
        if path == "/":
            return True
        path = path.rsplit("/", 1)[0] or "/"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel-out", type=Path, required=True)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--dtb", type=Path, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    config = (args.kernel_out / ".config").read_text().splitlines()
    for setting in ("CONFIG_SERIAL_QCOM_GENI=y", "CONFIG_SERIAL_QCOM_GENI_LEGACY_HS=y"):
        if setting not in config:
            raise ValueError(f"missing {setting}")
    builtins = (args.kernel_out / "modules.builtin").read_text().splitlines()
    if "kernel/drivers/tty/serial/qcom_geni_serial.ko" not in builtins:
        raise ValueError("GENI serial is not built in")
    info = (args.kernel_out / "modules.builtin.modinfo").read_bytes().split(b"\0")
    aliases = [v.split(b"=", 1)[1].decode() for v in info
               if v.startswith(b"qcom_geni_serial.alias=")]
    modalias = "of:NtestTtestCqcom,msm-geni-serial-hs"
    if not any(fnmatch.fnmatchcase(modalias, alias) for alias in aliases):
        raise ValueError("built-in driver lacks the legacy HS alias")
    for dtb in args.dtb:
        nodes = fdt(dtb.read_bytes())
        count = 0
        for path, props in nodes.items():
            compat = props.get("compatible", b"").split(b"\0")
            if not enabled(nodes, path):
                continue
            if b"qcom,msm-geni-one-wire-serial" in compat:
                raise ValueError(f"{dtb}: enabled one-wire UART needs a separate driver")
            if b"qcom,msm-geni-serial-hs" not in compat:
                continue
            count += 1
            if props.get("clock-names", b"").rstrip(b"\0") != b"se-clk":
                raise ValueError(f"{dtb}: unexpected clock at {path}")
            if props.get("interconnect-names", b"").rstrip(b"\0").split(b"\0") != [
                    b"qup-core", b"qup-config", b"qup-memory"]:
                raise ValueError(f"{dtb}: unexpected interconnects at {path}")
        if not count:
            raise ValueError(f"{dtb}: no enabled legacy HS UART")
    plan = json.loads(args.plan.read_text())
    changed = 0
    for group in plan["groups"].values():
        row = group["modules"].get("msm_geni_serial")
        if row is None:
            continue
        if row["status"] != "missing":
            raise ValueError("expected an unresolved vendor module")
        original = Path(row["original_path"])
        symbols = subprocess.check_output(["readelf", "-Ws", str(original)], text=True)
        if any(line.split()[-1].startswith("__ksymtab_")
               for line in symbols.splitlines() if line.split()):
            raise ValueError("vendor module exports symbols requiring review")
        row.update(status="builtin", builtin_module="qcom_geni_serial",
                   source="experimental legacy HS FIFO binding")
        changed += 1
    if not changed:
        raise ValueError("no vendor GENI serial entries")
    plan["flashable"] = False
    with args.output.open("x") as out:
        json.dump(plan, out, indent=2, ensure_ascii=False)
        out.write("\n")


if __name__ == "__main__":
    main()
