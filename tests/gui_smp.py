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


def cpu_ticks(shell):
    stat = shell("busybox cat /proc/stat")
    return [(int(user), int(idle)) for user, idle in
            re.findall(r"^cpu\d+\s+(\d+)\s+\d+\s+\d+\s+(\d+)", stat, re.M)]


def exercise(disk, cpus):
    os.environ["SOLIN_CPUS"] = str(cpus)
    with gui(disk) as (_, shell):
        cpuinfo = shell("busybox cat /proc/cpuinfo")
        assert re.findall(r"^processor\s*:\s*(\d+)", cpuinfo, re.M) == [
            str(index) for index in range(cpus)
        ], cpuinfo
        idle_start = cpu_ticks(shell)
        time.sleep(2)
        idle = [end[1] - start[1] for start, end in zip(idle_start, cpu_ticks(shell))]
        assert len(idle) == cpus and min(idle) > 140, idle
        jobs = [background(shell, "spin"), background(shell, "spin")]
        before = cpu_ticks(shell)
        time.sleep(2)
        after = cpu_ticks(shell)
        ticks = [end[0] - start[0] for start, end in zip(before, after)]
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
        print(f"{cpus} vCPU(s), two-second samples, idle ticks {idle}, user ticks {ticks}", flush=True)


def main():
    with TemporaryDirectory(prefix="solin-smp-") as disk:
        subprocess.run(["make", "install-dash", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
        exercise(disk, 1)
        exercise(disk, 2)


if __name__ == "__main__":
    main()
