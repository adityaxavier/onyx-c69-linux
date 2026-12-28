# SPDX-License-Identifier: GPL-2.0-only
"""Runs the browser on the simulated panel, with a small web site of its own."""
import http.server, os, pwd, shutil, signal, struct, subprocess, sys, tempfile
import threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 758, 1024
KEY = dict(prev=104, next=109, centre=158, power=116)

PAGES = {
    "/": """<title>Test home</title><h1>Test home</h1>
      <p><a href=/long id=a>A long page</a><p><a href=/form>A form</a>
      <p><a href=/pop target=_blank>A new window</a>
      <p><a href=/book.epub download>A book</a>
      <p><a href=/ask>A question</a><p><a href=/moving>Never still</a>""",
    "/long": "<title>Long</title>" + "".join(
        f"<p>Paragraph {i}. " + "Words to read. " * 12 for i in range(60)),
    "/form": """<title>Form</title><form action=/got><p>Name
      <input name=q id=q><p><select name=s id=s><option>Red<option>Green
      <option>Blue</select><p><button>Send</button></form>""",
    "/pop": "<title>Popped</title><h1>Popped up</h1>",
    "/ask": """<title>Ask</title><h1 id=r>none</h1><button
      onclick="r.textContent=confirm('Really?')?'yes':'no'">Ask</button>""",
    "/moving": """<title>Moving</title><h1 id=t></h1><script>
      setInterval(()=>t.textContent=Date.now(),30)</script>""",
    "/cookie": "<title>Cookie</title><script>document.title=document.cookie||'no cookie'</script>",
}


class Web(http.server.BaseHTTPRequestHandler):
    seen = None  # each Sim has its own

    def do_GET(self):
        self.seen.append((self.path, dict(self.headers)))
        path = self.path.split("?")[0]
        if path == "/book.epub":
            body, kind = b"PK not really a book", "application/epub+zip"
        elif path == "/got":
            body, kind = b"<title>Got it</title><h1>Got it</h1>", "text/html"
        elif path in PAGES:
            body = ("<!doctype html><meta name=viewport content='width="
                    "device-width'>" + PAGES[path]).encode()
            kind = "text/html"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        if path == "/":
            self.send_header("Set-Cookie", "kept=yes; Max-Age=99999")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


class Sim:
    def __init__(self, app, engine, epdd, fast=True, extra_env=None):
        self.app = os.path.abspath(app)
        self.dir = tempfile.mkdtemp(prefix="c69web")
        os.chmod(self.dir, 0o755)
        self.panel = self.dir + "/panel.pgm"
        self.fifo = self.dir + "/input"
        os.mkfifo(self.fifo)
        self.books, self.conf = self.dir + "/Books", self.dir + "/conf"
        self.data = self.dir + "/data"
        for d in (self.conf, self.data, self.data + "/inbox"):
            os.mkdir(d)
        if os.geteuid() == 0:
            u = pwd.getpwnam("c69web")
            for d in (self.data, self.data + "/inbox"):
                os.chown(d, u.pw_uid, u.pw_gid)
        self.env = dict(os.environ, C69_EPD_SOCK=self.dir + "/run/display.sock",
                        C69_EPD_SIM_OUT=self.panel, C69_INPUT_FIFO=self.fifo,
                        C69_BROWSER_ENGINE=engine, C69_BROWSER_DATA=self.data,
                        C69_BROWSER_CONFIG=self.conf, C69_BOOKS=self.books,
                        HOME=self.dir, **(extra_env or {}))
        if fast:
            self.env["C69_EPD_SIM_FAST"] = "1"
        self.epdd = subprocess.Popen([epdd, "--sim"], env=self.env,
                                     stderr=subprocess.DEVNULL)
        self.log = open(self.dir + "/log", "w+")
        self.in_fd = os.open(self.fifo, os.O_RDWR)
        self.web = http.server.ThreadingHTTPServer(
            ("127.0.0.1", 0), type("OwnWeb", (Web,), {"seen": []}))
        self.seen = self.web.RequestHandlerClass.seen
        threading.Thread(target=self.web.serve_forever, daemon=True).start()
        self.url = f"http://localhost:{self.web.server_port}"
        self.proc, self.groups = None, set()
        self.until(lambda: os.path.exists(self.env["C69_EPD_SOCK"]), "epdd")

    def start(self, *args):
        self.proc = subprocess.Popen([self.app, *args], env=self.env,
                                     stdout=self.log, stderr=self.log)

    def until(self, f, what="", timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            r = f()
            if r:
                return r
            time.sleep(.03)
        raise AssertionError("timed out waiting for " + what)

    def ev(self, *events):
        os.write(self.in_fd, b"".join(struct.pack("qqHHi", 0, 0, *e)
                                      for e in events))

    def press(self, *names, hold=0, gap=.05):
        for n in names:
            self.ev((1, KEY[n], 1), (0, 0, 0))
            if hold:
                time.sleep(hold)
            self.ev((1, KEY[n], 0), (0, 0, 0))
            time.sleep(gap)

    def _at(self, x, y):
        return (3, 53, x * 1072 // W), (3, 54, y * 1448 // H)

    def drag(self, x, y, x2, y2, slow=False):
        self.ev((3, 47, 0), (3, 57, 5), *self._at(x, y), (0, 0, 0))
        time.sleep(.5 if slow else .05)
        self.ev(*self._at(x2, y2), (0, 0, 0))
        time.sleep(.03)
        self.ev((3, 57, -1), (0, 0, 0))
        time.sleep(.1)

    def tap(self, x, y):
        self.drag(x, y, x, y)

    def pixels(self):
        try:
            with open(self.panel, "rb") as f:
                d = f.read()[-W * H:]
            return d if len(d) == W * H else b""
        except FileNotFoundError:
            return b""

    def settle(self, quiet=1.2, timeout=20):
        """Waits until the panel has not changed for a while."""
        last, since, end = self.pixels(), time.time(), time.time() + timeout
        while time.time() < end:
            time.sleep(.05)
            p = self.pixels()
            if p != last:
                last, since = p, time.time()
            elif p and time.time() - since > quiet:
                return p
        raise AssertionError("the panel never came to rest")

    def asked_for(self, start):
        """Waits for a request and returns it with its headers."""
        return self.until(lambda: [r for r in self.seen
                                   if r[0].startswith(start)], start)[-1]

    def engine_pids(self):
        """Every process of Chromium, also those that outlived the first."""
        found = {}
        for p in filter(str.isdigit, os.listdir("/proc")):
            try:
                with open(f"/proc/{p}/stat") as f:
                    found[int(p)] = int(f.read().rsplit(")", 1)[1].split()[2])
                with open(f"/proc/{p}/cmdline", "rb") as f:
                    if (self.data + "/profile").encode() in f.read():
                        self.groups.add(found[int(p)])
            except OSError:
                pass
        return sorted(p for p, group in found.items() if group in self.groups)

    def shot(self, path):
        from PIL import Image
        Image.frombytes("L", (W, H), self.pixels()).save(path)

    def end(self):
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            self.proc.wait(8)
        return self.proc and self.proc.returncode

    def stop(self):
        self.end()
        self.epdd.terminate()
        self.epdd.wait()
        self.web.shutdown()
        shutil.rmtree(self.dir)
