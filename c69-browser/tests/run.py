# SPDX-License-Identifier: GPL-2.0-only
"""Drives the real browser and the real Chromium with buttons and touch.

As root it needs an account named c69web (useradd c69web). Use
--epdd PATH for c69-epdd, by default the simulator build next door."""
import argparse, os, signal, subprocess, sys, time, traceback
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sim import Sim

MENU_SAVE, MENU_MARK = 8, 5  # rows below the first


def home(s, page="/"):
    s.start(s.url + page)
    s.asked_for(page)
    return s.settle()


def pick(s, n):
    """Opens the nth link on the screen, with the buttons only."""
    s.press("centre")
    s.settle(.4)
    s.press(*["next"] * n, "centre")


def menu(s, n):
    s.press("centre", hold=.8)
    s.settle(.4)
    s.press(*["next"] * n, "centre")


def test_open_scroll_follow(s):
    home(s)
    agent = s.asked_for("/")[1]["User-Agent"]
    assert "Headless" not in agent and " Mobile Safari/" in agent, agent
    pick(s, 0)
    s.asked_for("/long")
    a = s.settle()
    s.press("next")
    b = s.settle(.6)
    assert a != b, "page down did nothing"
    s.press("prev")
    assert s.settle(.6) == a, "page up did not come back"
    s.drag(300, 800, 300, 300)
    assert s.settle(.6) == b, "a flick is a page down"
    s.drag(300, 500, 300, 380, slow=True)
    assert s.settle(.6) not in (a, b), "a slow drag moves a little"


def test_form(s):
    home(s, "/form")
    pick(s, 0)  # the text field: the keyboard comes up on q
    s.settle(.8)
    s.press("centre", "next", "centre")
    s.settle(.8)
    s.press("centre", hold=.8)  # keyboard away
    s.settle(.8)
    pick(s, 1)  # the list
    s.settle(.8)
    s.press("next", "centre")  # Green
    s.settle(.8)
    pick(s, 2)
    assert s.asked_for("/got")[0] == "/got?q=qw&s=Green", s.seen[-1]


def test_new_window_and_back(s):
    a = home(s)
    pick(s, 2)
    s.asked_for("/pop")
    assert s.settle() != a
    s.tap(40, 35)
    assert s.settle() == a, "back should close the new window"


def test_download(s):
    home(s)
    pick(s, 3)
    path = s.books + "/book.epub"
    s.until(lambda: os.path.exists(path) and os.path.getsize(path), "book")
    with open(path, "rb") as f:
        assert f.read() == b"PK not really a book"
    s.until(lambda: not os.listdir(s.data + "/inbox"), "inbox to be emptied")


def test_question(s):
    home(s, "/ask")
    pick(s, 0)
    s.settle(.8)
    s.press("centre")  # OK
    yes = s.settle()
    pick(s, 0)
    s.settle(.8)
    s.press("next", "centre")  # Cancel
    assert s.settle() != yes


def test_restless_page(s):
    s.start(s.url + "/moving")
    s.asked_for("/moving")
    time.sleep(8)
    last, changes = s.pixels(), 0
    for _ in range(110):
        time.sleep(.1)
        p = s.pixels()
        changes += bool(p) and p != last
        last = p or last
    assert 1 <= changes <= 4, f"{changes} refreshes in 11 s"


def test_save_page_and_bookmark(s):
    home(s, "/long")
    menu(s, MENU_SAVE)
    path = s.books + "/Long.pdf"
    s.until(lambda: os.path.exists(path) and os.path.getsize(path), "PDF")
    with open(path, "rb") as f:
        assert f.read(5) == b"%PDF-"
    menu(s, MENU_MARK)
    s.until(lambda: os.path.exists(s.conf + "/bookmarks"), "bookmarks")
    with open(s.conf + "/bookmarks") as f:
        assert f"{s.url}/long\tLong\n" in f.read()


def test_restart_keeps_cookies(s):
    home(s)
    assert len(s.engine_pids()) > 2
    assert s.end() == 0
    s.until(lambda: not s.engine_pids(), "Chromium to be gone", 2)
    s.start(s.url + "/cookie")
    assert s.asked_for("/cookie")[1].get("Cookie") == "kept=yes"


def test_no_answer(s):
    s.start("http://localhost:9/")
    failed = s.settle()
    s.press("next", "next", "centre")  # Bookmarks
    assert s.settle(.6) != failed
    assert s.proc.poll() is None


def test_local_file(s):
    path = s.dir + "/my page.html"
    with open(path, "w") as f:
        f.write(f"<title>Mine</title><img src={s.url}/from-file>")
    os.chmod(path, 0o600)
    s.start(path)
    s.asked_for("/from-file")
    s.end()
    s.start("file:///nowhere.html")
    s.settle()
    assert s.proc.poll() is None


def test_engine_dies(s):
    a = home(s)
    s.engine_pids()
    os.kill(min(s.groups), signal.SIGKILL)
    assert s.settle() != a
    s.press("centre")
    assert s.proc.wait(5) == 0


def test_covered_and_back(s):
    a = home(s)
    ctl = os.path.join(os.path.dirname(s.epdd.args[0]), "c69-epdctl")
    subprocess.run([ctl, "pattern"], env=s.env, check=True)
    s.until(lambda: s.pixels() == a, "the page to come back")


def test_no_engine(s):
    s.env["C69_BROWSER_ENGINE"] = "/nonexistent"
    s.start()
    assert s.proc.wait(5) == 127


def test_chromium_is_confined(s):
    home(s)
    renderers = 0
    for p in s.engine_pids():
        if os.geteuid() == 0:
            assert os.stat(f"/proc/{p}").st_uid != 0, "Chromium runs as root"
        with open(f"/proc/{p}/cmdline") as f:
            line = f.read()
        assert "--no-sandbox" not in line
        if "--type=renderer" in line:
            renderers += 1
            with open(f"/proc/{p}/status") as f:
                assert "Seccomp:\t2" in f.read(), "renderer has no sandbox"
    assert renderers


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--engine", required=True)
    ap.add_argument("--epdd", default=here + "/../../c69-ui/build/c69-epdd")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("only", nargs="*")
    a = ap.parse_args()
    tests = [(n, f) for n, f in globals().items() if n.startswith("test_") and
             (not a.only or any(o in n for o in a.only))]

    def run(t):
        s = Sim(a.app, a.engine, os.path.abspath(a.epdd))
        try:
            t[1](s)
            return True
        except Exception:
            s.log.flush()
            with open(s.dir + "/log") as f:
                tail = "".join(l for l in f if "c69-browser" in l)
            print("FAILED", t[0], traceback.format_exc(), tail, sep="\n")
            try:
                s.shot(f"/tmp/{t[0]}.png")
            except Exception:
                pass
            return False
        finally:
            s.stop()

    with ThreadPoolExecutor(a.jobs) as ex:
        ok = list(ex.map(run, tests))
    for t, r in zip(tests, ok):
        print("ok  " if r else "FAIL", t[0])
    return not all(ok)


if __name__ == "__main__":
    sys.exit(main())
