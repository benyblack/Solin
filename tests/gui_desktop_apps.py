"""Run the Applications, clipboard and xedit workflows on both Solin releases."""
import argparse
from pathlib import Path
import subprocess

from gui import ROOT, build_guest, volume
from gui_clipboard import exercise as clipboard
from gui_launcher import exercise as launcher
from gui_xedit import exercise as xedit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-xapps", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            launcher(disk, args.screenshots, label)
            clipboard(disk, args.screenshots, label)
            xedit(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
