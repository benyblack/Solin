# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Boot one and two vCPUs and verify that independent jobs run in parallel."""
import os
import re
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, gui
from milestones import background


def user_ticks(shell):
    stat = shell("busybox cat /proc/stat")
    return [int(ticks) for ticks in re.findall(r"^cpu\d+\s+(\d+)", stat, re.M)]


def exercise(disk, cpus):
    os.environ["SOLIN_CPUS"] = str(cpus)
    with gui(disk) as (_, shell):
        cpuinfo = shell("busybox cat /proc/cpuinfo")
        assert re.findall(r"^processor\s*:\s*(\d+)", cpuinfo, re.M) == [
            str(index) for index in range(cpus)
        ], cpuinfo
        jobs = [background(shell, "spin"), background(shell, "spin")]
        before = user_ticks(shell)
        time.sleep(2)
        after = user_ticks(shell)
        ticks = [end - start for start, end in zip(before, after)]
        assert len(ticks) == cpus and min(ticks) > 140, ticks
        if cpus == 2:
            assert sum(ticks) > 300, ticks
        for pid in jobs:
            assert shell("kill " + pid) == ""
        deadline = time.monotonic() + 2
        while "spin" in shell("ps"):
            assert time.monotonic() < deadline, "A killed job remained runnable"
            time.sleep(0.02)
        assert "consistent" in shell("fsck")
        print(f"{cpus} vCPU(s), user ticks over two seconds: {ticks}", flush=True)


def main():
    with TemporaryDirectory(prefix="solin-smp-") as disk:
        subprocess.run(["make", "install-dash", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
        exercise(disk, 1)
        exercise(disk, 2)


if __name__ == "__main__":
    main()
