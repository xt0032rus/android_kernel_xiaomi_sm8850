# SPDX-License-Identifier: GPL-2.0-only
"""Classify UFS probe records per Linux boot and log source."""
import re
from collections import defaultdict

MARK = "MYRON_UFS_V1"
UUID = r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}"
RELEASE = r"6\.18\.[0-9]+-myron-ufsrec"
RECORD = re.compile(rf"{MARK} boot=({UUID}) target=(\w+) ((?:[\w]+=[\w.,:/+-]+ *)+)")
EARLY = re.compile(rf"{MARK} boot=unknown target=\w+ result=FAIL reason=[A-Z_]+(?: errno=\d+)?")
BANNER = re.compile(r"\bLinux version (\S+)")
STORAGE = re.compile(r"ufsh[cp]|\bufs\b|1d84000|1d80000|smmu|iommu|ramoops|\bscsi\b|\bsd[a-z]+\d*\b|"
                     r"rpmh|cmd-db|bcm.voter|gcc.canoe|\binterconnect\b|\bKernel panic\b", re.I)
FAULT = re.compile(r"\bfault\b|\bfatal\b|\btimed? ?out\b|\btimeout\b|\bfailed\b|\bfailure\b|"
                   r"\bI/O error\b|\bUIC error\b|\bDevice not responding\b", re.I)
SID = re.compile(r"(?:\bsid|\bstream(?:[ _-]?id)?|\bcbfrsynra)\s*[=: ]\s*0x0*60\b", re.I)


def excerpt(raw, pmsg=False):
    # Android pmsg also carries unrelated userspace logs. Keep protocol records only there.
    lines = []
    for line in raw.decode(errors="replace").splitlines():
        if MARK in line:
            lines.extend(m.group() for m in EARLY.finditer(line))
            for match in RECORD.finditer(line):
                lines.append(match.group(0).strip())
        elif not pmsg and (BANNER.search(line) or STORAGE.search(line) or SID.search(line)):
            lines.append(line.strip())
    return "\n".join(lines) + ("\n" if lines else "")


def valid_read(row):
    return (row.get("bytes") == "65536" and row.get("geometry") in ("1,0", "0,1", "1,1")
            and re.fullmatch(r"[0-9a-f]{64}", row.get("sha256", "")) is not None
            and re.fullmatch(r"sd[a-z]+[0-9]+", row.get("block", "")) is not None
            and re.fullmatch(r"\d+:\d+", row.get("dev", "")) is not None
            and row.get("size", "").isdigit() and int(row["size"]) >= 65536)


def sequence(rows, target):
    if target == "qemu":
        return "QEMU_ONLY"
    if target != "canoe":
        return "UNKNOWN_TARGET"
    if any(r.get("result") == "FAIL" for r in rows):
        return "PROBE_FAILED"
    stages = [r for r in rows if r.get("stage") != "WAIT"]
    if len(stages) != 4:
        return "INCOMPLETE"
    start, attach, read, end = stages
    if not (start.get("stage") == "START" and re.fullmatch(RELEASE, start.get("release", ""))
            and attach.get("stage") == "ATTACHED" and attach.get("sid") == "0x60/0"
            and attach.get("driver") == "ufshcd-qcom" and attach.get("domain") in ("DMA", "DMA-FQ")
            and attach.get("luns", "").isdigit() and int(attach["luns"]) >= 1
            and read.get("stage") == "READ" and valid_read(read)
            and read.get("luns") == attach["luns"] and end.get("result") == "PHONE_PASS"):
        return "INCOMPLETE"
    return "PHONE_READ_OBSERVED"


def analyze(sources, live_id=None):
    reports = defaultdict(list)
    for name, content in sources.items():
        logs = content.splitlines()
        boots = defaultdict(list)
        for num, line in enumerate(logs):
            for m in RECORD.finditer(line):
                boots[(m[1], m[2])].append((num, dict(x.split("=", 1) for x in m[3].split())))
        banners = [(n, m[1]) for n, line in enumerate(logs) if (m := BANNER.search(line))]
        problems = [line for line in logs if MARK not in line and FAULT.search(line)
                    and re.search("smmu|iommu|ufsh|1d84000|I/O error|Kernel panic", line, re.I)]
        for (boot, target), numbered in boots.items():
            rows = [row for _, row in numbered]
            outcome = sequence(rows, target)
            single = len(boots) == 1
            full = (single and not name.startswith("pmsg-") and len(banners) == 1
                    and banners[0][0] < numbered[0][0] and banners[0][1] == rows[0].get("release"))
            if name == "dmesg" and live_id and live_id != boot:
                full = False
            result = {"source": name, "probe": outcome, "kernel_log_from_start": full,
                      "last": rows[-1], "read": next((r for r in rows if r.get("stage") == "READ"), None)}
            result["deferred"] = [r for r in rows if r.get("stage") == "DEFERRED"]
            if problems and not name.startswith("pmsg-"):
                result["kernel_errors_to_review"] = problems[:32]
                result["ufs_fault"] = single and any(SID.search(p) or "1d84000" in p for p in problems)
            reports[(boot, target)].append(result)

    answer = []
    for (boot, target), obs in reports.items():
        states = {r["probe"] for r in obs}
        if target != "canoe":
            status = "QEMU_ONLY" if target == "qemu" else "UNKNOWN_TARGET"
        elif "PROBE_FAILED" in states or any(r.get("ufs_fault") for r in obs):
            status = "FAIL"
        elif "PHONE_READ_OBSERVED" not in states:
            status = "INCOMPLETE"
        elif any(r.get("kernel_errors_to_review") for r in obs):
            status = "READ_OBSERVED_REVIEW_KERNEL_ERRORS"
        elif any(r["kernel_log_from_start"] and r["probe"] == "PHONE_READ_OBSERVED" for r in obs):
            status = "PHONE_READ_CONFIRMED"
        else:
            status = "READ_OBSERVED_KERNEL_LOG_NEEDED"
        answer.append({"boot_id": boot, "target": target, "current_boot": boot == live_id,
                       "status": status, "sources": obs})
    return answer
