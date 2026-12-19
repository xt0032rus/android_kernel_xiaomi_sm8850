#!/usr/bin/env python3
"""Check Myron CDSP request manager bindings in merged DTBs."""
import argparse
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).parent / "dt-source"))
from source_dt import cells, fdt


def inspect(nodes):
    def enabled(path):
        while True:
            if nodes[path].get("status", b"okay").rstrip(b"\0") not in (b"ok", b"okay"):
                return False
            if path == "/":
                return True
            path = path.rsplit("/", 1)[0] or "/"

    def matches(compat):
        return [p for p, props in nodes.items()
                if compat in props.get("compatible", b"").split(b"\0") and enabled(p)]

    channels = matches(b"qcom,msm-cdsprm-rpmsg")
    managers = matches(b"qcom,msm-cdsp-rm")
    if len(channels) != 1 or len(managers) != 1:
        raise ValueError("expected one CDSP RPMsg channel and one resource manager")
    channel, manager = channels[0], managers[0]
    if manager.rsplit("/", 1)[0] != channel:
        raise ValueError("resource manager is not a child of the RPMsg channel")
    props = nodes[channel]
    if props.get("qcom,glink-channels", b"").rstrip(b"\0") != b"cdsprmglink-apps-dsp":
        raise ValueError("unexpected GLINK channel")
    intents = cells(props.get("qcom,intents", b""))
    if not intents or len(intents) % 2:
        raise ValueError("invalid intent pairs")
    props = nodes[manager]
    cores = cells(props.get("qcom,qos-cores", b""))
    latency = cells(props.get("qcom,qos-latency-us", b""))
    hold = cells(props.get("qcom,qos-maxhold-ms", b""))
    if not cores or len(set(cores)) != len(cores) or len(latency) != 1 or len(hold) != 1:
        raise ValueError("invalid QoS properties")
    return {"channel": channel, "manager": manager, "cores": cores,
            "latency_us": latency[0], "max_hold_ms": hold[0], "intents": intents}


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
        json.dump({"scope": "DT structure only. RPMsg and QoS are untested.",
                   "dtbs": report}, out, indent=2)
        out.write("\n")


if __name__ == "__main__":
    main()
