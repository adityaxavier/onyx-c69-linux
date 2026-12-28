#!/usr/bin/env python3
"""End-to-end tests: real KOReader, fake display service, fake keys and touch.

  KOREADER_DIR=/path/to/lib/koreader tests/run.py [--shots DIR] [--runner CMD] [scenario...]

Scenarios run in parallel. --runner prefixes KOReader's LuaJIT, for example
with "qemu-aarch64 -cpu cortex-a53 -L /usr/aarch64-linux-gnu" to test the ARM build.
"""
import argparse, os, shutil, stat, subprocess, sys, tempfile, time
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fake_epdd import *

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
ap = argparse.ArgumentParser()
ap.add_argument("--shots")
ap.add_argument("--runner")
ap.add_argument("--epdd", help="real c69-epdd binary, run with --sim")
ap.add_argument("--dashboard", help="real c69-dashboard binary, for the shelf scenario; needs --epdd")
ap.add_argument("scenario", nargs="*")
opt = ap.parse_args()
SLOW = 4 if opt.runner else 1


class App:
    def __init__(self, name, touch=False, args=(), dashboard=False):
        self.name, self.n = name, 0
        self.root = tempfile.mkdtemp(prefix="c69-" + name + "-")
        self.books = self.root + "/books"
        os.mkdir(self.books)
        subprocess.check_call([sys.executable, HERE + "/books.py", self.books])
        self.epdd = RealEpdd(self.root, opt.epdd) if opt.epdd else Epdd(self.root)
        self.inp = Inputs(self.root, touch)
        ko = os.environ["KOREADER_DIR"]
        if opt.runner:
            d = self.root + "/koreader"
            os.mkdir(d)
            for f in os.listdir(ko):
                if f != "luajit":
                    os.symlink(f"{ko}/{f}", f"{d}/{f}")
            self.script(d + "/luajit", f'exec {opt.runner} {ko}/luajit "$@"')
            ko = d
        bin_ = self.root + "/bin"
        os.mkdir(bin_)
        self.script(bin_ + "/poweroff", f"touch {self.root}/powered-off")
        self.env = dict(os.environ, C69_EPD_SOCK=self.epdd.sock_path, C69_INPUT_ROOT=self.root,
                        C69_BOOKS=self.books, KO_HOME=self.root + "/ko", HOME=self.root,
                        C69_READER_SHARE=TOP + "/share", KOREADER_DIR=ko, PATH=bin_ + ":" + os.environ["PATH"])
        self.log = open(self.root + "/log", "w")
        if dashboard:
            return self.start_dashboard()
        self.p = subprocess.Popen([TOP + "/bin/c69-reader", *args], env=self.env,
                                  stdout=self.log, stderr=self.log, start_new_session=True)
        self.wait(lambda: self.epdd.updates, 30)
        if args:  # Keys are ignored until the book is open.
            self.wait(lambda: "Restoring user input" in open(self.root + "/log").read(), 30)
        self.epdd.settle(3.3, 60)  # A notice on the very first start stays up for 3 s.

    def start_dashboard(self):
        """The dashboard is in charge, and starts the launcher by itself. Key
        events go to both programs, as they do with real input devices."""
        self.script(self.root + "/reader", f"exec {TOP}/bin/c69-reader \"$@\" >>{self.root}/log 2>&1")
        os.makedirs(self.root + "/sysroot/etc/c69")
        open(self.root + "/sysroot/etc/c69/dashboard.conf", "w").write(f"reader={self.root}/reader\n")
        fifo = self.root + "/dash-input"
        os.mkfifo(fifo)
        self.inp.also = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
        env = dict(self.env, C69_SYSROOT=self.root + "/sysroot", C69_INPUT_FIFO=fifo)
        self.p = subprocess.Popen([opt.dashboard], env=env, start_new_session=True,
                                  stdout=open(self.root + "/dash.log", "w"), stderr=subprocess.STDOUT)
        self.wait(lambda: self.epdd.updates, 10)
        self.settle(1.5)

    def script(self, path, body):
        open(path, "w").write("#!/bin/sh\n" + body + "\n")
        os.chmod(path, 0o755)

    def wait(self, cond, t=10):
        end = time.monotonic() + t * SLOW
        while not cond():
            assert time.monotonic() < end, "timed out"
            time.sleep(0.05)

    def settle(self, quiet=0.7):
        self.epdd.settle(quiet * SLOW, 30 * SLOW)

    def shot(self, label):
        self.n += 1
        if opt.shots:
            self.epdd.shot(f"{opt.shots}/{self.name}-{self.n:02d}-{label}.png")

    def do(self, label, action, changes=True):
        """Runs an action, and checks whether the panel changed. Returns its updates."""
        before, seen = self.epdd.panel.copy(), len(self.epdd.updates)
        action()
        if changes:
            self.wait(lambda: len(self.epdd.updates) > seen)
        self.settle()
        assert self.p.poll() is None, f"{label}: reader exited with {self.p.poll()}"
        changed = bool((before != self.epdd.panel).any())
        self.shot(label)
        assert changed == changes, f"{label}: panel {'changed' if changed else 'did not change'}"
        return self.epdd.updates[seen:]

    def key(self, code, label, hold=0.05, changes=True):
        return self.do(label, lambda: self.inp.key(code, hold), changes)

    def ended(self, code=0):
        self.wait(lambda: self.p.poll() is not None, 15)
        assert self.p.returncode == code, self.p.returncode
        log = open(self.root + "/log").read()
        assert "stack traceback" not in log, log[-3000:]

    def cleanup(self):
        if self.p.poll() is None:
            os.killpg(self.p.pid, 9)
        if opt.epdd:
            self.epdd.stop()


def buttons():
    """Everything with three keys: list, book, menus, back out to the dashboard."""
    a = App("buttons")
    a.shot("list")
    yield a
    a.key(PGDN, "focus-moves")
    first = a.epdd.panel.copy()
    a.key(PGDN, "focus-moves-on")
    a.key(PGUP, "focus-back")
    assert (first == a.epdd.panel).mean() > 0.999, "previous did not undo next"
    a.do("chord-menu", a.inp.chord)
    a.key(CENTRE, "menu-closed", hold=0.8)
    a.key(CENTRE, "exit-dialog", hold=0.8)
    a.key(CENTRE, "cancelled")
    a.key(CENTRE, "exit-dialog", hold=0.8)
    a.key(PGDN, "exit-focused")
    a.inp.key(CENTRE)
    a.ended()


def reading():
    """A book given on the command line: page turns, panels, an image page."""
    root_book = tempfile.mkdtemp(prefix="c69-book-")
    subprocess.check_call([sys.executable, HERE + "/books.py", root_book])
    a = App("reading", args=[root_book + "/Alice.epub"])
    a.shot("page1")
    yield a
    page1 = a.epdd.panel.copy()
    up = a.key(PGDN, "page2")
    if not opt.epdd:
        assert all(u[1] == PARTIAL for u in up), up
        assert all(u[2] & 1 for u in up), "text page was dithered"
    a.key(PGUP, "page1-again")
    assert (page1 == a.epdd.panel).mean() > 0.999
    flags = [u for _ in range(12) for u in a.key(PGDN, "on")]
    assert opt.epdd or {u[2] & 1 for u in flags if u[5] > 700} == {0, 1}, "chapter 2 has a picture, the rest is text"
    assert opt.epdd or any(u[1] == FULL for u in flags), "no periodic anti-ghosting flash"
    a.key(CENTRE, "top-menu")
    a.key(CENTRE, "closed", hold=0.8)
    a.key(CENTRE, "font-panel", hold=0.8)
    a.key(CENTRE, "closed", hold=0.8)
    # The daemon goes away and comes back: reader must survive and redraw.
    a.epdd.stop()
    a.epdd.panel[:] = 0
    a.epdd.start()
    a.key(PGDN, "after-daemon-restart")
    assert a.epdd.panel.mean() > 128, "screen not redrawn"
    # Covered by another app: keys are not ours.
    a.epdd.focus(False)
    a.settle()
    a.key(PGDN, "covered", changes=False)
    a.epdd.focus(True)
    a.settle()
    a.key(PGDN, "uncovered")


def stop():
    """The dashboard sends SIGTERM to the launcher: position kept, nothing left."""
    d = tempfile.mkdtemp(prefix="c69-book-")
    subprocess.check_call([sys.executable, HERE + "/books.py", d])
    a = App("stop", args=[d + "/Alice.epub"])
    yield a
    for n in range(3):
        a.key(PGDN, "on")
    a.p.terminate()
    a.ended(0)
    left = subprocess.run(["pgrep", "-g", str(a.p.pid), "-f", "launch.lua"], capture_output=True, text=True).stdout
    assert not left, "KOReader still running"
    meta = open(d + "/Alice.sdr/metadata.epub.lua").read()
    assert '["percent_finished"]' in meta and '["percent_finished"] = 0,' not in meta, meta


def shelf():
    """Read a book from the dashboard's Shelf, come back, find the progress there."""
    a = App("shelf", dashboard=True)
    yield a
    index = a.root + "/sysroot/var/cache/c69-shelf/index.tsv"
    rows = lambda: [l.split("\t") for l in open(index).read().split("\n")[1:-1]]
    done = lambda: os.path.exists(index) and "\tdone\n" in open(index).read()
    running = lambda: subprocess.run(["pgrep", "-g", str(a.p.pid), "-f", "launch.lua"],
                                     capture_output=True).returncode == 0
    a.inp.listening = running

    def leave():
        a.inp.chord()
        a.wait(lambda: not running(), 15)
        a.wait(lambda: subprocess.run(["pgrep", "-g", str(a.p.pid), "-f", "index.lua"],
                                      capture_output=True).returncode != 0, 30)
        a.settle(2.5)

    a.wait(done, 30)
    a.settle(2.5)
    a.shot("shelf")
    assert [r[5] for r in rows()] == ["Alice’s Adventures in Wonderland", "Sample"], rows()
    a.do("opening", lambda: a.inp.key(CENTRE))
    a.wait(running)
    a.epdd.settle(3.5, 60)
    a.shot("book")
    for _ in range(3):
        a.key(PGDN, "page")
    leave()
    a.shot("shelf-after-reading")
    assert int(rows()[0][1]) > 10 and int(rows()[0][2]) > 3, rows()
    # Stopping the dashboard takes the reader with it.
    a.do("opening", lambda: a.inp.key(CENTRE))
    a.wait(running)
    a.epdd.settle(3.5, 60)
    a.p.terminate()
    a.wait(lambda: a.p.poll() is not None)
    a.wait(lambda: not running(), 8)


def leaf():
    """Opened on one picture: the page keys go through the folder."""
    d = tempfile.mkdtemp(prefix="c69-pics-")
    subprocess.check_call([sys.executable, HERE + "/library.py", d])
    p = d + "/sd/DCIM/"
    for f in os.listdir(p):
        os.remove(p + f)
    for n, shade in enumerate((250, 130, 20)):
        Image.new("L", (300, 400), shade).save(f"{p}{n}.png")
    a = App("leaf", args=[p + "1.png"])
    yield a
    dark = lambda: (a.epdd.panel == 0).mean()
    mid = dark()
    assert 0.3 < mid < 0.7, mid
    a.key(PGDN, "next")
    a.epdd.settle(1.5, 30)
    assert dark() > 0.85, dark()
    a.key(PGUP, "back")
    a.epdd.settle(1.5, 30)
    assert abs(dark() - mid) < 0.05, dark()
    a.key(PGUP, "first")
    a.epdd.settle(1.5, 30)
    assert dark() < 0.15, dark()
    a.epdd.settle(2.5, 30)
    a.inp.key(CENTRE, hold=0.9)
    a.wait(lambda: a.p.poll() is not None, 15)
    assert a.p.returncode == 0, a.p.returncode


def pdf():
    """PDF with a photo-like image: dithered, not thresholded."""
    d = tempfile.mkdtemp(prefix="c69-book-")
    subprocess.check_call([sys.executable, HERE + "/books.py", d])
    a = App("pdf", args=[d + "/Sample.pdf"])
    a.shot("page1")
    yield a
    up = a.key(PGDN, "page2")
    assert opt.epdd or all(not u[2] & 1 for u in up), "image page was thresholded"
    a.key(PGDN, "page3")


def images():
    """Single pictures in the usual formats, and a comic, from the command line."""
    d = tempfile.mkdtemp(prefix="c69-pics-")
    subprocess.check_call([sys.executable, HERE + "/books.py", d, "pictures"])
    a = None
    for f in sorted(os.listdir(d)):
        if a:
            a.cleanup()
        a = App("images", args=[d + "/" + f])
        a.shot(f)
        if f == "comic.cbz":
            yield a
            first = a.epdd.panel.copy()
            a.key(PGDN, "comic-page2")
            assert (first == a.epdd.panel).mean() < 0.99, "comic did not turn to page 2"
            # Nothing of page 1 may remain: page 2 has sky at the top, not page 1's dark ground.
            assert (a.epdd.panel[:40] == 0).mean() < 0.7, "a strip of page 1 is left on page 2"
            a.key(PGDN, "comic-page3")
        # A dithered picture is a mix of black and white, unlike an error message.
        dark = (a.epdd.panel == 0).mean()
        assert 0.1 < dark < 0.9, f"{f}: {dark:.0%} black"


def power():
    """Sleep screen, keys dead while asleep, wake, long press shuts down."""
    a = App("power")
    a.shot("list")
    yield a
    awake = a.epdd.panel.copy()
    a.key(POWER, "asleep")
    a.key(PGDN, "asleep-key", changes=False)
    a.key(CENTRE, "asleep-centre", hold=0.8, changes=False)
    a.key(POWER, "awake")
    assert (awake == a.epdd.panel).mean() > 0.99, "list not restored"
    a.key(PGDN, "keys-work-again")
    a.inp.key(POWER, hold=3.6 * (1 if SLOW == 1 else 1.5))
    a.wait(lambda: os.path.exists(a.root + "/powered-off"), 15)
    a.shot("powered-off")


def touch():
    """With a touch panel: taps, and the keys keep turning pages."""
    d = tempfile.mkdtemp(prefix="c69-book-")
    subprocess.check_call([sys.executable, HERE + "/books.py", d])
    a = App("touch", touch=True, args=[d + "/Alice.epub"])
    a.shot("page1")
    yield a
    page1 = a.epdd.panel.copy()
    a.do("tap-right", lambda: a.inp.tap(700, 600))
    a.do("tap-left", lambda: a.inp.tap(40, 600))
    assert (page1 == a.epdd.panel).mean() > 0.999
    a.key(PGDN, "key-page")
    a.do("tap-top", lambda: a.inp.tap(380, 20))
    a.do("tap-outside", lambda: a.inp.tap(380, 950))


ALL = [buttons, reading, stop, pdf, images, leaf, power, touch]


def run(f):
    t, a = time.monotonic(), None
    try:
        g = f()
        a = next(g)
        for _ in g:
            pass
        log = open(a.root + "/log").read()
        assert "stack traceback" not in log, "Lua error, see log"
        print(f"PASS {f.__name__} ({time.monotonic() - t:.0f} s)")
        return 0
    except Exception as e:
        import traceback
        traceback.print_exc()
        print(f"FAIL {f.__name__}: {e}" + (f" (log: {a.root}/log)" if a else ""))
        return 1
    finally:
        if a:
            a.cleanup()


if __name__ == "__main__":
    if opt.shots:
        os.makedirs(opt.shots, exist_ok=True)
    if len(opt.scenario) == 1:
        sys.exit(run(globals()[opt.scenario[0]]))
    flags = [x for x in sys.argv[1:] if x not in opt.scenario]
    ps = [subprocess.Popen([sys.executable, __file__, *flags, n])
          for n in (opt.scenario or [f.__name__ for f in ALL] + ["shelf"] * bool(opt.dashboard))]
    sys.exit(max(p.wait() for p in ps))
