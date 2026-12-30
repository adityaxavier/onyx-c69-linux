# SPDX-License-Identifier: GPL-2.0-only
"""The display protocol, spoken directly from Python."""
import mmap, os, signal, socket, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Sim, W, H

FMT = "<4I5i92s"
HELLO, UPDATE, DONE, FOCUS = 1, 2, 3, 4
EAGAIN, EINVAL, EIO = 11, 22, 5


class App:
    def __init__(self, path, hello=True):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.s.settimeout(5)
        self.s.connect(path)
        if hello:
            self.send(HELLO, 1)
            m = self.recv()
            assert m[0] == HELLO and m[4:8] == (W, 0, W, H), m
            self.path = m[9].rstrip(b"\0").decode()
            with open(self.path, "r+b") as f:
                self.fb = mmap.mmap(f.fileno(), W * H)
            assert self.recv()[0::8] == (FOCUS, 1)

    def send(self, t, mode=0, flags=0, marker=0, x=0, y=0, w=0, h=0):
        self.s.send(struct.pack(FMT, t, mode, flags, marker, x, y, w, h, 0, b""))

    def recv(self):
        return struct.unpack(FMT, self.s.recv(128))

    def fill(self, v, x=0, y=0, w=W, h=H):
        for j in range(y, y + h):
            self.fb[j * W + x:j * W + x + w] = bytes([v]) * w

    def update(self, marker, **k):
        k = {**dict(w=W, h=H), **k}
        self.send(UPDATE, marker=marker, **k)
        m = self.recv()
        assert m[0] == DONE and m[3] == marker, m
        return m[8]


def region(px, x, y, w, h):
    return b"".join(px[j * W + x:j * W + x + w] for j in range(y, y + h))


def main(build):
    s = Sim(build)
    try:
        s.start_epdd()
        a = App(s.sock)
        # The first update starts from unknown glass, so it clears it.
        a.fill(0, 100, 200, 50, 60)
        assert a.update(7) == 0
        px = s.pixels()
        assert region(px, 100, 200, 50, 60) == bytes(3000)
        assert px.count(0) == 3000
        # Only the region asked for is taken from the framebuffer.
        a.fill(0)
        assert a.update(8, x=10, y=20, w=30, h=40) == 0
        assert s.pixels().count(0) == 3000 + 1200
        # Out of range is clipped, empty is refused, nothing crashes.
        assert a.update(9, x=-50, y=-50, w=60, h=60) == 0
        assert s.pixels().count(0) == 3000 + 1200 + 100
        assert a.update(10, x=W, w=5) == -EINVAL
        assert a.update(11, x=2**31 - 1, y=2**31 - 1, w=2**31 - 1,
                        h=2**31 - 1) == -EINVAL
        assert a.update(12, mode=9) == -EINVAL
        # Mid grey dithers to about half black; FAST and NO_DITHER do not.
        a.fill(128)
        assert a.update(13) == 0
        assert .45 < s.pixels().count(0) / (W * H) < .55
        assert a.update(14, mode=1) == 0
        assert s.pixels().count(0) == 0
        a.fill(127)
        assert a.update(15, flags=1) == 0
        assert s.pixels().count(255) == 0
        print("ok   drawing")

        a.fill(255)
        a.fill(0, 0, 0, W, 10)
        a.update(20)
        first = s.pixels()
        b = App(s.sock)
        assert a.recv()[0::8] == (FOCUS, 0)
        assert s.pixels() == first, "connecting alone must not draw"
        assert b.update(1, mode=2) == 0
        assert s.pixels().count(0) == 0
        assert a.update(21) == -EAGAIN
        assert s.pixels().count(0) == 0
        a.fill(0, 0, 0, W, 20)
        b.s.close()  # as if it crashed
        assert a.recv()[0::8] == (FOCUS, 1)
        s.until(lambda: s.pixels().count(0) == 20 * W)
        s.until(lambda: not os.path.exists(b.path))
        print("ok   hand-over and return")

        bad = App(s.sock, hello=False)
        bad.s.send(b"nonsense")
        assert bad.s.recv(128) == b""
        old = App(s.sock, hello=False)
        old.send(HELLO, 99)
        assert old.s.recv(128) == b""
        early = App(s.sock, hello=False)
        early.send(UPDATE, w=5, h=5)
        assert early.s.recv(128) == b""
        assert a.update(22) == 0
        print("ok   bad clients are dropped")

        # A second daemon must not fight over the panel.
        import subprocess
        assert subprocess.run([s.build + "/c69-epdd", "--sim"], env=s.env,
                              stderr=subprocess.DEVNULL).returncode == 1
        assert a.update(23) == 0

        # A restart carries on without clearing: the glass is remembered.
        want = s.pixels()
        s.epdd.send_signal(signal.SIGTERM)
        assert s.epdd.wait(5) == 0
        s.start_epdd()
        a = App(s.sock)
        a.fb[:] = want
        assert a.update(1) == 0
        print("ok   restart")

        # High voltage failing is reported, and the next update recovers.
        s.epdd.terminate(); s.epdd.wait(5)
        os.unlink(os.path.dirname(s.sock) + "/panel.state")
        s.env["C69_EPD_SIM_FAIL_AT"] = "2"
        s.start_epdd()
        a = App(s.sock)
        a.fill(0, 0, 0, 100, 100)
        assert a.update(1) == -EIO
        assert a.update(2) == 0
        assert s.pixels().count(0) == 10000
        print("ok   drive failure")
    finally:
        s.stop()


main(sys.argv[1])
