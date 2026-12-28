# SPDX-License-Identifier: GPL-2.0-only
"""Checks the order of high voltage, frames and sleep on a mocked kernel."""
import itertools, os, subprocess, sys, tempfile, time

build = os.path.abspath(sys.argv[1])


def run(extra, seconds, clients):
    with tempfile.TemporaryDirectory() as d:
        env = dict(os.environ, C69_EPD_SOCK=d + "/s", MOCK_LOG=d + "/log",
                   **extra)
        p = subprocess.Popen([build + "/c69-epdd"], stderr=subprocess.DEVNULL,
                             env=dict(env, LD_PRELOAD=build + "/mock_kernel.so"))
        while not os.path.exists(d + "/s"):
            time.sleep(.02)
        codes = [subprocess.run([build + "/c69-epdctl", c], env=env,
                                stderr=subprocess.DEVNULL).returncode
                 for c in clients]
        time.sleep(seconds)
        early = open(d + "/log").read().split("\n")[:-1]
        p.terminate()
        assert p.wait(5) == 0
        return codes, early, open(d + "/log").read().split("\n")[:-1]


def squash(log):
    return [k if n == 1 else f"{k} x{n}" for k, n in
            ((k, len(list(g))) for k, g in itertools.groupby(log))]


def drive(n):
    return ["hv 1", f"flip drive x{n}", "flip idle x2", "hv 0"]


WAKE = ["blank 0", "tps open", "drm open", "setcrtc fb101"]
SLEEP = ["hv 0", "tps close", "drm close", "blank 4"]


def check(got, want):
    # Consecutive "hv 0" from a drive and the sleep after it are one state.
    a, b = squash(got), squash(squash_expand(want))
    assert a == b, "\n got %s\nwant %s" % (a, b)


def squash_expand(w):
    out = []
    for x in w:
        k, _, n = x.partition(" x")
        out += [k] * int(n or 1)
    return out


codes, early, log = run({}, 0, ["pattern"])
assert codes == [0]
check(log, WAKE + drive(14) + drive(14) + drive(12) + SLEEP)
print("ok   first picture: black, white, draw, then sleep on exit")

codes, early, log = run({}, 10.6, ["pattern"])
check(early, WAKE + drive(14) + drive(14) + drive(12) + SLEEP)
assert log == early, "slept twice"
print("ok   sleeps by itself after 10 s")

for ms in "600", "99999":  # the second one never comes: draws anyway
    codes, early, log = run({"MOCK_RESYNC": ms}, 0, ["pattern"])
    assert codes == [0]
    check(log, WAKE + drive(14) + drive(14) + drive(12) + SLEEP)
print("ok   waits for the kernel's link resets")

codes, early, log = run({"MOCK_FLIP_FAIL": "5"}, 0, ["pattern"])
assert codes == [1]
check(log, WAKE + ["hv 1", "flip drive x4", "flip fails"] + SLEEP[:0] +
      ["hv 0"] + SLEEP)
print("ok   a failed frame cuts the voltage")

codes, early, log = run({"MOCK_WIDE": "1"}, 0, ["pattern"])
assert codes == [1] and "hv 1" not in log and log[-1] == "blank 4", log
print("ok   refuses an unknown panel")
