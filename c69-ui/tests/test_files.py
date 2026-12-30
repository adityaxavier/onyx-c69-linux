# SPDX-License-Identifier: GPL-2.0-only
"""The Files screen: opens, copies, moves, renames and deletes real files."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Sim, write


def main(build):
    s = Sim(build, mounted=True)
    sd, home = s.root + "/mnt/sd", s.root + "/root"
    big = os.urandom(3 << 20)
    for n in "abc":
        write(s.root, f"/mnt/sd/Box/{n}.txt", n)
    os.symlink(s.root + "/etc", sd + "/Box/link")
    open(sd + "/book.epub", "wb").write(big)
    write(s.root, "/mnt/sd/page.html", "x")
    write(s.root, "/root/book.epub", "another one")
    write(s.root, "/etc/passwd", "x")
    for name, path in (("reader", s.reader), ("browser", s.dir + "/browser")):
        with open(path, "w") as f:
            f.write(f'#!/bin/sh\n[ "$1" = --index ] || echo {name} "$1" '
                    f'>> {s.dir}/opened\n')
        os.chmod(path, 0o755)
    opened = lambda: open(s.dir + "/opened").read().splitlines() \
        if os.path.exists(s.dir + "/opened") else []
    back = lambda n=1: [s.press("centre", hold=.8) for _ in range(n)]

    def row(n):
        s.tap(200, 160 + 78 * n + 39)
    try:
        s.start_epdd()
        s.start_dash()
        back()
        row(1)              # Files: Back, My files (104 high), SD card
        s.tap(200, 160 + 78 + 104 + 39)
        # Back, Box, book.epub, page.html, New folder
        row(2)
        row(1)              # Back, Open, Copy, Move, Rename, Delete
        s.until(lambda: opened() == ["reader /mnt/sd/book.epub"])
        time.sleep(.5)
        back()
        row(3)
        s.press("centre")   # the browser comes first for a web page
        s.until(lambda: len(opened()) == 2)
        assert opened()[1] == "browser /mnt/sd/page.html", opened()
        time.sleep(.5)
        back()
        print("ok   opens books and pages")

        row(2)
        row(2)              # copy book.epub
        back()
        s.tap(200, 160 + 78 + 50)
        row(1)              # Back, Copy here
        s.until(lambda: os.path.exists(home + "/book (2).epub"))
        assert open(home + "/book (2).epub", "rb").read() == big
        assert open(home + "/book.epub").read() == "another one\n"
        assert not any("part" in f for f in os.listdir(home))
        time.sleep(2.3)
        print("ok   copies without replacing anything")

        back()
        s.tap(200, 160 + 78 + 104 + 39)
        row(1)              # Box: Back, link, a, b, c, New, Change
        s.tap(200, 160 + 78 * 6 + 50)
        row(2)              # move Box (no Open row): Back, Copy, Move
        back()
        s.tap(200, 160 + 78 + 50)
        row(1)
        s.until(lambda: os.path.exists(home + "/Box/c.txt"))
        assert not os.path.exists(sd + "/Box")
        assert os.path.islink(home + "/Box/link")
        time.sleep(2.3)
        print("ok   moves a folder")

        # Back, Books, Box, ...: delete Box, but not what its link points to.
        row(2)
        s.tap(200, 160 + 78 * 6 + 50)
        row(4)
        s.press("centre")   # "Keep it" comes first
        assert os.path.exists(home + "/Box")
        row(4)
        row(1)
        s.until(lambda: not os.path.exists(home + "/Box"))
        assert os.path.exists(s.root + "/etc/passwd")
        time.sleep(2.3)
        print("ok   deletes a folder, not what it links to")

        # Back, Books, book (2).epub, book.epub: rename the last one.
        row(3)
        row(4)
        for _ in range(4):
            s.tap(380, 890)  # delete key
        s.tap(12 + 36, 500)
        s.tap(660, 890)
        s.until(lambda: any("1" in f for f in os.listdir(home)))
        assert sorted(os.listdir(home)) == ["Books", "book (2).epub", "book.1"
                                            ], os.listdir(home)
        print("ok   renames")

        # System files: nothing there can be changed.
        back(1)
        s.tap(200, 160 + 78 + 104 + 78 + 50)
        row(1)              # etc: Back, c69, passwd
        row(2)
        before = s.pixels()
        row(5)
        row(3)
        assert os.path.exists(s.root + "/etc/passwd")
        assert s.pixels() == before
        log = open(s.dir + "/dash.log").read()
        assert not [c for c in s.wpa.log if c.startswith("GONE")], s.wpa.log
        assert s.dash.poll() is None and "Warn" not in log, log
        print("ok   system files stay as they are")
    except BaseException:
        s.shot("/tmp/failed-files.pgm")
        raise
    finally:
        s.stop()


main(sys.argv[1])
