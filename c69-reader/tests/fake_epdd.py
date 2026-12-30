"""Stand-in for c69-epdd and the C69's input devices, for tests off the device.

Speaks c69_epd.h version 1, keeps a model of the 1-bit panel (partial updates
touch only the given rectangle) and feeds key and touch events through FIFOs.
"""
import mmap, os, select, socket, struct, subprocess, threading, time
import numpy as np
from PIL import Image

MSG = struct.Struct("<4I4ii92s")
HELLO, UPDATE, DONE, FOCUS = 1, 2, 3, 4
PARTIAL, FAST, FULL = 0, 1, 2
W, H = 758, 1024
B = np.array([[0]])
for _ in range(3):
    B = np.block([[4 * B, 4 * B + 2], [4 * B + 3, 4 * B + 1]])
BAYER = np.tile((B + 0.5) * 4, (H // 8 + 1, W // 8 + 1))[:H, :W]
PGUP, PGDN, CENTRE, POWER = 104, 109, 158, 116


class Epdd:
    def __init__(self, root, stride=768):
        self.root, self.stride, self.epoch = root, stride, 0
        self.panel = np.full((H, W), 255, np.uint8)
        self.updates, self.conn = [], None
        self.sock_path = root + "/display.sock"
        self.start()

    def start(self):
        self.epoch += 1
        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)
        self.lsock = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.lsock.bind(self.sock_path)
        self.lsock.listen(4)
        self.alive = True
        self.thread = threading.Thread(target=self.serve, args=(self.lsock,), daemon=True)
        self.thread.start()

    def stop(self):
        self.alive = False
        self.thread.join()
        if self.conn:
            self.conn.close()
            self.conn = None
        self.lsock.close()

    def serve(self, lsock):
        while self.alive:
            rl = select.select([s for s in (lsock, self.conn) if s], [], [], 0.05)[0]
            if lsock in rl:
                self.conn, _ = lsock.accept()
                continue
            if not rl:
                continue
            try:
                data = self.conn.recv(1024)
            except ConnectionError:
                data = b""
            if not data:
                self.conn = None
                continue
            assert len(data) == 128, len(data)
            t, mode, flags, marker, x, y, w, h, st, _ = MSG.unpack(data)
            if t == HELLO:
                assert mode == 1
                path = f"{self.root}/fb{self.epoch}"
                with open(path, "wb") as f:
                    f.write(b"\xff" * (self.stride * H))
                f = open(path, "r+b")
                self.fb = np.frombuffer(mmap.mmap(f.fileno(), 0), np.uint8).reshape(H, self.stride)
                self.reply(HELLO, x=self.stride, w=W, h=H, path=path)
            elif t == UPDATE:
                assert 0 <= x and 0 <= y and w > 0 and h > 0 and x + w <= W and y + h <= H, (x, y, w, h)
                if mode == FULL:
                    x, y, w, h = 0, 0, W, H
                src = self.fb[y:y+h, x:x+w].copy()
                thr = 128 if mode == FAST or flags & 1 else BAYER[y:y+h, x:x+w]
                self.panel[y:y+h, x:x+w] = np.where(src >= thr, 255, 0)
                self.updates.append((time.monotonic(), mode, flags, x, y, w, h))
                self.reply(DONE, marker=marker)

    def reply(self, t, marker=0, x=0, y=0, w=0, h=0, status=0, path=""):
        try:
            self.conn.send(MSG.pack(t, 0, 0, marker, x, y, w, h, status, path.encode()))
        except BrokenPipeError:
            pass  # The app has just exited.

    def focus(self, on):
        self.reply(FOCUS, status=int(on))

    def settle(self, quiet=0.8, timeout=20):
        """Waits until the panel has not changed for a while."""
        end = time.monotonic() + timeout
        start = time.monotonic()
        while time.monotonic() < end:
            last = max(start, self.updates[-1][0] if self.updates else 0)
            if time.monotonic() - last > quiet:
                return
            time.sleep(0.05)
        raise TimeoutError("panel never settled")

    def shot(self, path):
        Image.fromarray(self.panel.copy()).save(path)


class RealEpdd(Epdd):
    """The real c69-epdd in its simulator mode. It does not tell modes and
    flags, so entries in updates only carry the time."""

    def __init__(self, root, binary):
        self.binary, self.out = binary, root + "/panel.pgm"
        self.seen, self.cover = None, None
        super().__init__(root)

    def start(self):
        env = dict(os.environ, C69_EPD_SOCK=self.sock_path, C69_EPD_SIM_OUT=self.out, C69_EPD_SIM_FAST="1")
        self.p = subprocess.Popen([self.binary, "--sim"], env=env, stdout=open(self.root + "/epdd.log", "a"), stderr=subprocess.STDOUT)
        while not os.path.exists(self.sock_path):
            assert self.p.poll() is None, "c69-epdd exited"
            time.sleep(0.02)
        self.alive = True
        self.thread = threading.Thread(target=self.watch, daemon=True)
        self.thread.start()

    def stop(self):
        self.alive = False
        self.thread.join()
        self.p.kill()
        self.p.wait()
        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)

    def watch(self):
        while self.alive:
            try:
                st = os.stat(self.out)
                if (st.st_mtime_ns, st.st_ino) != self.seen:
                    im = np.array(Image.open(self.out).convert("L"))
                    self.seen = (st.st_mtime_ns, st.st_ino)
                    if im.shape == (H, W):
                        self.panel = im
                        self.updates.append((time.monotonic(),))
            except (OSError, ValueError, SyntaxError):
                pass  # Not there yet, or half written.
            time.sleep(0.02)

    def focus(self, on):
        """Another app connects on top of the reader, or leaves again."""
        if on:
            self.cover.close()
            return
        self.cover = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.cover.connect(self.sock_path)
        self.cover.send(MSG.pack(HELLO, 1, 0, 0, 0, 0, 0, 0, 0, b""))
        self.cover.recv(128)


def bits(codes):
    v = sum(1 << c for c in codes)
    words = []
    while v:
        words.insert(0, f"{v & (2**64 - 1):x}")
        v >>= 64
    return " ".join(words) or "0"


class Inputs:
    """sysfs descriptions plus FIFOs. Numbering differs from the real device on purpose."""

    def __init__(self, root, touch=False):
        self.root, self.fd, self.also = root, {}, None
        self.listening = lambda: True
        os.makedirs(root + "/dev/input")
        self.add(3, "gpio-keys", key=[PGUP, PGDN])
        self.add(5, "pm8941_pwrkey", key=[POWER])
        self.add(7, "pm8941_resin", key=[CENTRE])
        self.add(1, "something-else", key=[200])
        if touch:
            self.add(2, "touch", key=[330], abs_=[0x2f, 0x35, 0x36, 0x39])
        self.dev = {PGUP: 3, PGDN: 3, POWER: 5, CENTRE: 7}
        psy = root + "/sys/class/power_supply/onyx-c69-charger"
        os.makedirs(psy)
        open(psy + "/voltage_now", "w").write("3870000\n")
        open(psy + "/status", "w").write("Discharging\n")

    def add(self, n, name, key=(), abs_=()):
        d = f"{self.root}/sys/class/input/event{n}/device/capabilities"
        os.makedirs(d)
        open(d + "/key", "w").write(bits(key) + "\n")
        open(d + "/abs", "w").write(bits(abs_) + "\n")
        open(d + "/../name", "w").write(name + "\n")
        p = f"{self.root}/dev/input/event{n}"
        os.mkfifo(p)
        self.fd[n] = os.open(p, os.O_RDWR | os.O_NONBLOCK)

    def ev(self, n, *events):
        t = time.monotonic()
        data = b"".join(struct.pack("<qqHHi", int(t), int(t % 1 * 1e6), *e) for e in (*events, (0, 0, 0)))
        if self.also is not None:
            os.write(self.also, data)
        # Unlike an input device, a FIFO would keep events for a later reader.
        if self.listening():
            os.write(self.fd[n], data)

    def key(self, code, hold=0.05):
        self.ev(self.dev[code], (1, code, 1))
        time.sleep(hold)
        self.ev(self.dev[code], (1, code, 0))

    def chord(self):
        for v in (1, 0):
            for c in (PGUP, PGDN):
                self.ev(3, (1, c, v))
                time.sleep(0.03)

    def tap(self, x, y):
        self.ev(2, (3, 0x2f, 0), (3, 0x39, 1), (3, 0x35, x), (3, 0x36, y), (1, 330, 1))
        time.sleep(0.06)
        self.ev(2, (3, 0x39, -1), (1, 330, 0))

    def fingers(self, a, b, seconds=0.5, steps=12, rest=0):
        """Two fingers, each from one point to another; b None: only one finger.
        The first lands first, the second lifts last, as fingers do."""
        paths = [p for p in (a, b) if p]
        at = lambda p, k: [round(u + (v - u) * k / steps) for u, v in zip(*p)]
        def put(k, down=False):
            evs = []
            for n, p in enumerate(paths):
                x, y = at(p, k)
                evs += [(3, 0x2f, n)] + ([(3, 0x39, 10 + n)] if down else []) + [(3, 0x35, x), (3, 0x36, y)]
                if down:
                    self.ev(2, *evs, *([(1, 330, 1)] if n == 0 else []))
                    evs = []
                    time.sleep(0.02)
            if evs:
                self.ev(2, *evs)
        put(0, True)
        time.sleep(rest)
        for k in range(1, steps + 1):
            time.sleep(seconds / steps)
            put(k)
        for n in range(len(paths)):
            self.ev(2, (3, 0x2f, n), (3, 0x39, -1), *([(1, 330, 0)] if n == len(paths) - 1 else []))
            time.sleep(0.02)
