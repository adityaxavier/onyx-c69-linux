# SPDX-License-Identifier: GPL-2.0-only
"""Linux on the first partition of the card, books on the second: nothing may
offer to remove the card or mount the system's partition."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Sim


def sweep(s):
    """Taps the whole list, a third of a row at a time."""
    for y in range(160 + 78 + 10, 960, 26):
        s.tap(200, y)


def main(build):
    for mounted in True, False:
        s = Sim(build, mounted=mounted, linux_on_card=True)
        os.makedirs(s.root + "/mnt/sd", exist_ok=True)
        try:
            s.start_epdd()
            s.start_dash()
            s.press("centre", hold=.8)
            s.tap(200, 160 + 5 * 78 + 39)     # Storage
            if len(sys.argv) > 2:
                s.shot(f"{sys.argv[2]}/storage-{mounted}.pgm")
            sweep(s)
            log = open(s.dir + "/dash.log").read()
            assert "umount" not in log and "mmcblk1p1" not in log, log
            assert ("/dev/mmcblk1p2 /mnt/sd" in log) != mounted, log
            assert s.dash.poll() is None and "Warn" not in log, log
        finally:
            s.stop()
    print("ok   leaves the partition Linux runs from alone")


main(sys.argv[1])
