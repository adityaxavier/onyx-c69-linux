# SPDX-License-Identifier: GPL-2.0-only
"""Drives the real dashboard with button presses and touches."""
import os, stat, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Sim, W, H

KEYS = ["1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm."]


def type_by_touch(s, text):
    for c in text:
        if c == " ":
            s.tap(100, 890)
            continue
        sym = "!@#$%^&*()".find(c)
        if sym >= 0:
            s.tap(12 + 9 * 73 + 36, 794)
            s.tap(12 + sym * 73 + 36, 500)
            s.tap(450, 794)  # back to small letters
            continue
        for r, row in enumerate(KEYS):
            if c in row:
                s.tap(12 + row.index(c) * 73 + 36, 500 + r * 98)


def main(build):
    s = Sim(build)
    log = lambda: open(s.dir + "/dash.log").read()
    try:
        s.start_epdd()
        s.start_dash()

        # Holding centre on the shelf opens the menu, and again returns.
        shelf = s.pixels()
        s.press("centre", hold=.8)
        assert s.pixels() != shelf
        s.press("centre", hold=.8)
        s.press("centre", hold=.8)
        menu = s.pixels()

        # Wi-Fi: join a new network with an accented name.
        s.press("next", "next", "next", "centre", "next", "next", "next", "next", "centre")
        type_by_touch(s, "s3cret pw!")
        s.tap(660, 890)
        s.until(lambda: s.wpa.saves == 1, 8)
        assert s.wpa.nets[1] == dict(ssid=b"Caf\xc3\xa9 upstairs",
                                     psk="s3cret pw!", bad=False)
        assert s.wpa.current == 1 and "ENABLE_NETWORK all" in s.wpa.log
        print("ok   joins a network")

        # Wrong password: it is removed again and the old network returns.
        time.sleep(2.2)
        s.press("centre", hold=.8)
        s.press("centre", *["next"] * 7, "centre")
        type_by_touch(s, "wrongpass")
        s.tap(660, 890)
        s.until(lambda: "RECONNECT" in s.wpa.log, 8)
        assert sorted(s.wpa.nets) == [0, 1] and s.wpa.saves == 1
        print("ok   wrong password")

        s.press("centre", hold=.8)

        # Browser: covers the dashboard, buttons do not leak, menu returns.
        s.press("prev", "centre")  # not installed yet
        assert s.dash.poll() is None
        with open(s.dir + "/browser", "w") as f:
            f.write("#!/bin/sh\n%s/c69-epdctl clear\nsleep 1.5\n"
                    "exec %s/c69-epdctl pattern\n" % (s.build, s.build))
        os.chmod(s.dir + "/browser", 0o755)
        s.press("centre")
        time.sleep(3)
        s.press("prev", "prev")
        assert abs(s.pixels().count(0) - menu.count(0)) < 12000
        print("ok   browser opens and closes")

        # Touch: Settings, 12 hour clock, saved to disk.
        s.tap(300, 160 + 7 * 78 + 40)
        s.tap(300, 160 + 78 * 2 + 40)
        conf = open(s.root + "/etc/c69/dashboard.conf").read()
        assert "clock_24h=0" in conf and "utc_offset_min=330" in conf and \
            "home=/root\n" in conf, conf
        print("ok   touch and settings")

        # SD card: mounted without running programs from it.
        s.press("centre", hold=.8)
        s.press("prev", "prev", "centre", "next", "centre")
        assert "mount -o nosuid,nodev,noexec,noatime /dev/mmcblk1p1 /mnt/sd" \
            in log(), log()
        print("ok   SD card")

        # Android: only offered while c69-boot says it can be, and a failure
        # leaves a working screen.
        s.press("power")
        page = lambda: s.pixels()[56 * W:]  # without the clock
        plain = page()
        s.press("centre", hold=.8)
        tool, ran = s.root + "/usr/local/sbin/c69-boot", s.dir + "/ran"
        os.makedirs(os.path.dirname(tool))

        def boot(available, android):
            with open(tool, "w") as f:
                f.write(f'#!/bin/sh\necho "$1" >> {ran}\n'
                        f'[ "$1" = available ] && exit {available}\n'
                        f'exit {android}\n')
            os.chmod(tool, 0o755)
        boot(1, 0)
        s.press("power")
        assert page() == plain
        s.press("centre", hold=.8)
        boot(0, 1)
        s.press("power")
        offered = page()
        assert offered != plain
        s.tap(200, 160 + 3 * 78 + 39)
        assert "android" not in open(ran).read()
        s.press("next", "centre")
        s.until(lambda: "android" in open(ran).read())
        time.sleep(7)       # the message has gone again
        assert page() == offered and s.dash.poll() is None
        s.press("centre", hold=.8)
        print("ok   offers Android when it can, survives a failure")

        # Power off needs two steps and says so on the panel first.
        s.press("power", "next", "centre")
        assert "poweroff" not in log()
        s.press("next", "centre")
        s.until(lambda: "run: poweroff" in log())
        assert s.pixels().count(0) < 8000
        assert s.dash.poll() is None and "Warn" not in log(), log()
        print("ok   power off")
    except BaseException:
        s.shot("/tmp/failed-dashboard.pgm")
        raise
    finally:
        s.stop()


main(sys.argv[1])
