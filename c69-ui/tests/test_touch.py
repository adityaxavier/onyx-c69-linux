# SPDX-License-Identifier: GPL-2.0-only
"""c69-touch-test against a mocked controller."""
import os, subprocess, sys, tempfile

b = os.path.abspath(sys.argv[1])
with tempfile.TemporaryDirectory() as d:
    for n in ("i2c-0", "i2c-1"):
        open(f"{d}/{n}", "w").close()
    for mode, code, words in [
            ("d", 0, "touch works and is the right way up"),
            ("ds", 0, "touch works and is the right way up"),
            ("dm", 4, "Correction: mirror_x mirror_y"),
            ("n", 0, "only the kernel driver is missing"),
            ("nm", 4, "Correction: mirror_x mirror_y"),
            ("x", 1, "does not answer")]:
        r = subprocess.run([b + "/c69-touch-test"], capture_output=True,
                           text=True, timeout=20, env=dict(
                               os.environ, LD_PRELOAD=b + "/mock_touch.so",
                               MOCK_TOUCH=mode, MOCK_DIR=d))
        assert r.returncode == code and words in r.stdout, (mode, r)
        print("ok  ", mode, words)
