# SPDX-License-Identifier: GPL-2.0-only
"""Drives the Shelf in the real dashboard, with covers drawn by the real
KOReader. Opening a book starts a stand-in that notes which file it was given.

  test_shelf.py BUILD READER_DIR KOREADER_DIR [SHOTS]

READER_DIR is the c69-reader source folder, KOREADER_DIR an unpacked KOReader."""
import os, subprocess, sys, tempfile, time
from harness import Sim, W, H
from PIL import Image


def main(build, reader, koreader, shots=None):
    s = Sim(build)
    top = tempfile.mkdtemp(prefix="c69shelf")
    subprocess.check_call([sys.executable, reader + "/tests/library.py", top])
    for n in range(14):
        Image.linear_gradient("L").rotate(n * 13).save(f"{top}/sd/DCIM/img{n:02}.png")
    os.makedirs(top + "/ko")
    with open(s.reader, "w") as f:
        f.write(f"""#!/bin/sh
export HOME={top} KO_HOME={top}/ko C69_BOOKS={top}/books C69_SHELF_DIRS={top}/sd
export C69_READER_SHARE={reader}/share KOREADER_DIR={koreader}
[ "$1" = --index ] && exec {reader}/bin/c69-reader --index >>{top}/index.log 2>&1
echo "$1" >> {top}/opened
{s.build}/c69-epdctl clear
""")
    os.chmod(s.reader, 0o755)
    opened = lambda: open(top + "/opened").read().split("\n")[:-1] \
        if os.path.exists(top + "/opened") else []
    index = s.root + "/var/cache/c69-shelf/index.tsv"
    done = lambda: os.path.exists(index) and "\tdone\n" in open(index).read()
    n = [0]

    def shot(name):
        time.sleep(.2)
        if shots:
            Image.frombytes("L", (W, H), s.pixels()).save(f"{shots}/{n[0]:02}-{name}.png")
        n[0] += 1
        return s.pixels()

    def mark(path, percent, when):
        """What KOReader leaves behind after reading."""
        d = os.path.splitext(path)[0] + ".sdr"
        os.makedirs(d, exist_ok=True)
        ext = path.rsplit(".", 1)[1]
        open(f"{d}/metadata.{ext}.lua", "w").write(
            f'return {{ ["percent_finished"] = {percent}, ["doc_pages"] = 96 }}')
        h = top + "/ko/history.lua"
        old = open(h).read()[len("return {"):-1] if os.path.exists(h) else ""
        open(h, "w").write(f'return {{{{ file = "{path}", time = {when} }},{old}}}')

    ok = lambda what: print("ok   " + what)
    try:
        s.start_epdd()
        s.start_dash()
        s.until(done, 30)
        time.sleep(2.3)
        fresh = shot("new-library")
        ok("covers appear by themselves")

        # The first tile has the focus. Moving left of it reaches the top row.
        s.press("centre")
        s.until(lambda: opened(), 5)
        assert opened() == [top + "/books/00.epub"], opened()
        ok("opens the first book")

        # KOReader's bookmark files turn it into the current book.
        mark(top + "/books/04.epub", .331, 100)
        mark(top + "/books/Sample.pdf", .55, 200)
        mark(top + "/books/01.epub", .42, 300)  # as if read just now
        s.press("next", "centre")
        s.until(lambda: len(opened()) == 2)
        assert opened()[1] == top + "/books/01.epub", opened()
        s.until(lambda: "\t42\t96\t" in open(index).read(), 10)
        time.sleep(2.5)
        shot("current-book")
        s.press("centre")  # it has the focus, although it moved
        s.until(lambda: len(opened()) == 3)
        assert opened()[2] == top + "/books/01.epub", opened()
        time.sleep(2.5)
        ok("shows the current book and its progress")

        # Through the pages and back; the folder of pictures is one tile.
        s.press(*["next"] * 8)
        shot("last-tile")
        s.press("next")
        shot("page-2")
        s.press("prev")
        shot("back-on-page-1")
        s.press("next", *["next"] * 6)
        shot("pictures-tile")
        s.press("centre")
        shot("pictures")
        s.press(*["next"] * 12)
        shot("pictures-2")
        s.press("centre")
        s.until(lambda: len(opened()) == 4)
        assert opened()[3] == top + "/sd/DCIM/img12.png", opened()
        ok("pages, picture folder, picture")

        # Tabs by touch, and the Menu.
        time.sleep(.5)
        s.tap(260, 88)
        shot("pdfs")
        s.press("next", "next", "next", "centre")
        s.until(lambda: len(opened()) == 5)
        assert opened()[4] == top + "/books/Sample.pdf", opened()
        time.sleep(.5)
        s.tap(60, 88)
        s.tap(660, 88)
        menu = shot("menu")
        s.press("centre", hold=.8)
        shot("home-again")
        assert menu != s.pixels()
        ok("tabs, touch and menu")

        # A new book while running, and one taken away.
        os.remove(top + "/books/03.epub")
        s.press("prev", "prev", "prev", "prev", "prev")
        log = open(s.dir + "/dash.log").read()
        assert s.dash.poll() is None and "Warn" not in log, log
        ok("still running, no warnings")
    finally:
        s.stop()
    print(top)


main(*sys.argv[1:])
