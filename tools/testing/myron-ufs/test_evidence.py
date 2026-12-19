# SPDX-License-Identifier: GPL-2.0-only
import unittest

from evidence import analyze, excerpt

BOOT = "01234567-89ab-4cde-8123-456789abcdef"
SECOND = "fedcba98-7654-4321-9876-543210fedcba"
RELEASE = "6.18.32-myron-ufsrec"
BANNER = "Linux version " + RELEASE
MARK = "MYRON_UFS_V1 boot=" + BOOT + " target=canoe "
ROWS = [
    MARK + "stage=START release=" + RELEASE,
    MARK + "stage=ATTACHED driver=ufshcd-qcom sid=0x60/0 domain=DMA luns=3",
    MARK + "stage=READ block=sda4 dev=8:4 luns=3 bytes=65536 size=31457280 sha256=" + "2"*64 + " geometry=1,1",
    MARK + "result=PHONE_PASS",
]


def verdict(lines):
    return analyze({"dmesg": "\n".join(lines)}, BOOT)[0]["status"]


class TestEvidence(unittest.TestCase):
    def test_phone_sequence(self):
        self.assertEqual(verdict([BANNER, *ROWS]), "PHONE_READ_CONFIRMED")
        self.assertEqual(verdict(ROWS), "READ_OBSERVED_KERNEL_LOG_NEEDED")

    def test_missing_or_mixed_evidence(self):
        for lines in ([BANNER, ROWS[-1]], [BANNER, *reversed(ROWS)],
                      [BANNER, *(s.replace("0x60/0", "0x60/1") for s in ROWS)],
                      [BANNER, *(s.replace("geometry=1,1", "geometry=0,0") for s in ROWS)]):
            self.assertEqual(verdict(lines), "INCOMPLETE")
        reports = analyze({"dmesg": "\n".join([BANNER, *ROWS[:2], *(s.replace(BOOT, SECOND) for s in ROWS[2:])])})
        self.assertEqual([r["status"] for r in reports], ["INCOMPLETE", "INCOMPLETE"])
        reports = analyze({"console-ramoops-0": "\n".join([BANNER, *ROWS[:2]]),
                           "pmsg-ramoops-0": "\n".join(ROWS[2:])})
        self.assertEqual(reports[0]["status"], "INCOMPLETE")

    def test_real_fault_overrides_marker(self):
        self.assertEqual(verdict([BANNER, *ROWS, "arm-smmu 15000000: Unhandled context fault: cbfrsynra=0x60"]), "FAIL")
        self.assertEqual(verdict([BANNER, *ROWS, "arm-smmu: Unhandled context fault"]), "READ_OBSERVED_REVIEW_KERNEL_ERRORS")
        self.assertEqual(verdict([BANNER, *ROWS, MARK + "result=FAIL reason=DOMAIN"]), "FAIL")

    def test_archived_and_virtual(self):
        result = analyze({"pmsg-ramoops-0": "\n".join(ROWS)}, SECOND)[0]
        self.assertFalse(result["current_boot"])
        self.assertEqual(result["status"], "READ_OBSERVED_KERNEL_LOG_NEEDED")
        self.assertEqual(verdict([BANNER, *(s.replace("canoe", "qemu") for s in ROWS)]), "QEMU_ONLY")

    def test_log_minimization(self):
        raw = ("unrelated private entry\n" + ROWS[-1] + "\nLinux version x\n").encode()
        self.assertEqual(excerpt(raw, pmsg=True).strip(), ROWS[-1])
        early = "MYRON_UFS_V1 boot=unknown target=unknown result=FAIL reason=MOUNTS errno=13"
        self.assertEqual(excerpt(early.encode()).strip(), early)
        self.assertEqual(analyze({"dmesg": early}), [])


if __name__ == "__main__":
    unittest.main()
