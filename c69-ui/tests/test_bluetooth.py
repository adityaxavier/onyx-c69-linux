# SPDX-License-Identifier: GPL-2.0-only
"""The Bluetooth screens, against a stand-in for bluetoothd."""
import os, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Sim

HERE = os.path.dirname(os.path.abspath(__file__))


def main(build):
    top = tempfile.mkdtemp(prefix="c69bus")
    address = f"unix:path={top}/bus"
    with open(top + "/conf", "w") as f:
        f.write(f"""<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>system</type><listen>{address}</listen>
<policy context="default"><allow user="*"/><allow own="*"/>
<allow send_destination="*"/><allow send_type="method_call"/><allow send_type="signal"/>
<allow send_requested_reply="true" send_type="method_return"/>
<allow send_requested_reply="true" send_type="error"/>
<allow receive_type="method_call"/><allow receive_type="method_return"/>
<allow receive_type="error"/><allow receive_type="signal"/></policy></busconfig>""")
    daemon = subprocess.Popen(["dbus-daemon", "--nofork",
                               "--config-file=" + top + "/conf"])
    out = open(top + "/log", "w")

    def bluez():
        return subprocess.Popen([sys.executable, HERE + "/fake_bluez.py",
                                 address], stdout=out, stderr=out)
    log = lambda: open(top + "/log").read()
    has = lambda t: s.until(lambda: t in log(), 6)
    s = Sim(build, bus=address)
    s.until(lambda: os.path.exists(top + "/bus"))
    fake = None
    row = lambda n: s.tap(200, 160 + n)
    try:
        s.start_epdd()
        s.start_dash()
        s.press("centre", hold=.8)
        s.press(*["next"] * 4, "centre")     # no service yet
        fake = bluez()                       # found without reopening
        has("agent DisplayYesNo")
        time.sleep(2.3)
        row(78 + 39)                         # Back, Bluetooth: Off
        has("powered True")
        time.sleep(2.3)
        row(2 * 78 + 39)                     # Search
        has("search on")
        time.sleep(2.5)
        s.shot(top + "/found.pgm")
        print("ok   finds the service, switches on, searches")

        # Back, power, search, then page turner, phone, speaker (104 each).
        row(3 * 78 + 50)
        has("search off")
        s.press("centre")
        has("answer DisplayPasskey yes")
        time.sleep(.3)
        s.shot(top + "/code.pgm")
        has("trusted Page turner True")
        has("connect Page turner")
        time.sleep(2.3)
        s.shot(top + "/device.pgm")
        print("ok   pairs a page turner by typing a code on it")

        s.press("centre", hold=.8)
        s.tap(200, 160 + 3 * 78 + 104 + 50)
        s.press("centre")
        time.sleep(1)
        s.shot(top + "/same.pgm")
        assert "answer RequestConfirmation" not in log()
        s.press("next", "centre")            # No
        has("answer RequestConfirmation org.bluez.Error.Rejected")
        assert "connect Kim" not in log()
        time.sleep(1)
        s.press("centre")
        time.sleep(1)
        s.press("centre")                    # Yes
        has("answer RequestConfirmation yes")
        has("connect Kim")
        time.sleep(2.3)
        print("ok   asks before pairing with a phone")

        s.press("centre", hold=.8)
        s.shot(top + "/list.pgm")
        s.tap(200, 160 + 3 * 78 + 2 * 104 + 50)
        s.press("centre")
        has("pair Far speaker")
        time.sleep(1)
        s.shot(top + "/failed.pgm")
        s.press("centre", hold=.8)
        s.tap(200, 160 + 3 * 78 + 50)
        s.press("next", "centre")            # Disconnect, Forget
        has("forget Page turner")
        print("ok   explains a failure, forgets a device")

        # bluetoothd restarts: the dashboard signs in again.
        fake.terminate()
        fake.wait()
        time.sleep(2.5)
        fake = bluez()
        s.until(lambda: log().count("agent DisplayYesNo") == 2, 8)
        daemon.terminate()
        daemon.wait()
        time.sleep(2.5)
        dash = open(s.dir + "/dash.log").read()
        assert s.dash.poll() is None and "Warn" not in dash, dash
        assert "Traceback" not in log(), log()
        print("ok   survives restarts of bluetoothd and of D-Bus")
    except BaseException:
        if os.path.exists(s.panel):
            s.shot("/tmp/failed-bluetooth.pgm")
        print(log())
        raise
    finally:
        s.stop()
        for p in (fake, daemon):
            if p and p.poll() is None:
                p.terminate()
    if len(sys.argv) > 2:
        for n in ("found", "code", "device", "same", "list", "failed"):
            os.replace(f"{top}/{n}.pgm", f"{sys.argv[2]}/{n}.pgm")


main(sys.argv[1])
