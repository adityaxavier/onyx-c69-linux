# SPDX-License-Identifier: GPL-2.0-only
"""Runs c69-epdd on its simulated panel, a made-up device and a stand-in for
wpa_supplicant, so the real dashboard binary can be driven by button presses."""
import os, shutil, signal, socket, struct, subprocess, tempfile, threading, time

W, H = 758, 1024
KEY = dict(prev=104, next=109, centre=158, power=116)


def write(root, path, text):
    p = root + path
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as f:
        f.write(str(text) + "\n")


class FakeWpa(threading.Thread):
    """The subset of the wpa_supplicant control protocol the dashboard uses."""

    def __init__(self, path):
        super().__init__(daemon=True)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.s.bind(path)
        self.log = []
        self.nets = {0: dict(ssid=b"Home 5G", psk="oldpassword", bad=False)}
        self.current, self.saves = 0, 0
        self.passwords = {b"Home 5G": "oldpassword",
                          b"Caf\xc3\xa9 upstairs": "s3cret pw!",
                          b"Neighbour": "unknowable"}
        self.air = [("aa:00", 5745, -48, "[WPA2-PSK-CCMP][ESS]", r"Home 5G"),
                    ("aa:01", 2437, -60, "[WPA2-PSK-CCMP][ESS]", r"Home 5G"),
                    ("aa:02", 2412, -63, "[WPA2-PSK-CCMP][ESS]",
                     r"Caf\xc3\xa9 upstairs"),
                    ("aa:03", 2462, -71, "[ESS]", "Library guest"),
                    ("aa:04", 5180, -75, "[WPA2-EAP-CCMP][ESS]", "Office"),
                    ("aa:05", 2462, -79, "[WPA2-PSK-CCMP][ESS]", "Neighbour"),
                    ("aa:06", 2462, -80, "[WPA2-PSK-CCMP][ESS]", "")]

    def answer(self, c):
        w = c.split(" ", 3)
        if w[0] == "STATUS":
            if self.current is None:
                return "wpa_state=DISCONNECTED\n"
            n = self.nets[self.current]
            name = "".join(chr(b) if 32 <= b < 127 else "\\x%02x" % b
                           for b in n["ssid"])
            return (f"freq=5745\nssid={name}\nid={self.current}\n"
                    "wpa_state=COMPLETED\nip_address=192.168.1.42\n")
        if w[0] == "SIGNAL_POLL":
            return "RSSI=-48\nLINKSPEED=390\n"
        if w[0] == "SCAN_RESULTS":
            return "bssid / frequency / signal level / flags / ssid\n" + "".join(
                "\t".join(map(str, a)) + "\n" for a in self.air)
        if w[0] == "LIST_NETWORKS":
            return "network id / ssid / bssid / flags\n" + "".join(
                "%d\t%s\tany\t%s\n" % (
                    i, "".join(chr(b) if 32 <= b < 127 else "\\x%02x" % b
                               for b in n["ssid"]),
                    "[TEMP-DISABLED]" if n["bad"] else "")
                for i, n in self.nets.items())
        if w[0] == "ADD_NETWORK":
            i = max(self.nets, default=-1) + 1
            self.nets[i] = dict(ssid=b"", psk=None, bad=False)
            return f"{i}\n"
        if w[0] == "SET_NETWORK":
            n = self.nets[int(w[1])]
            if w[2] == "ssid":
                n["ssid"] = bytes.fromhex(w[3])
            elif w[2] == "psk":
                n["psk"] = w[3][1:-1]
            return "OK\n"
        if w[0] == "SELECT_NETWORK":
            i = int(w[1])
            n = self.nets[i]
            good = n["psk"] == self.passwords.get(n["ssid"])
            n["bad"] = not good
            self.current = i if good else None
            return "OK\n"
        if w[0] == "REMOVE_NETWORK":
            del self.nets[int(w[1])]
            if self.current == int(w[1]):
                self.current = None
            return "OK\n"
        if w[0] == "RECONNECT":
            self.current = 0 if 0 in self.nets else None
            return "OK\n"
        if w[0] == "DISCONNECT":
            self.current = None
            return "OK\n"
        if w[0] == "SAVE_CONFIG":
            self.saves += 1
            return "OK\n"
        return "OK\n"

    def run(self):
        while True:
            data, who = self.s.recvfrom(4096)
            c = data.decode()
            if c.split()[0] not in ("STATUS", "SIGNAL_POLL", "SCAN_RESULTS",
                                    "LIST_NETWORKS"):
                self.log.append(c)
            try:
                self.s.sendto(self.answer(c).encode(), who)
            except ConnectionRefusedError:
                self.log.append("GONE before the answer to " + c)


class Sim:
    def __init__(self, build, fast=True, sd=True, mounted=False,
                 linux_on_card=False,
                 bus="unix:path=/nonexistent"):
        self.build = os.path.abspath(build)
        self.dir = tempfile.mkdtemp(prefix="c69sim")
        self.root = self.dir + "/root"
        self.sock = self.dir + "/run/display.sock"
        self.panel = self.dir + "/panel.pgm"
        self.fifo = self.dir + "/input"
        self.reader = self.dir + "/reader"
        os.makedirs(self.root)
        os.mkfifo(self.fifo)
        self.env = dict(os.environ, C69_EPD_SOCK=self.sock,
                        C69_EPD_SIM_OUT=self.panel, C69_SYSROOT=self.root,
                        C69_INPUT_FIFO=self.fifo,
                        DBUS_SYSTEM_BUS_ADDRESS=bus)
        if fast:
            self.env["C69_EPD_SIM_FAST"] = "1"
        psy = "/sys/class/power_supply/onyx-c69-charger/"
        iio = "/sys/bus/iio/devices/iio:device0/"
        for p, v in {psy + "voltage_now": 3878000, psy + "online": 1,
                     psy + "status": "Not charging",
                     iio + "in_temp_die_temp_input": 34300,
                     iio + "in_temp_chg_temp_input": 49400,
                     "/etc/os-release": 'PRETTY_NAME="Alpine Linux v3.25"',
                     "/etc/c69/dashboard.conf":
                         "utc_offset_min=330\nreader=" + self.reader +
                         "\nbrowser=" + self.dir + "/browser",
                     "/proc/device-tree/model": "Onyx Boox C69HD (simulated)",
                     "/proc/uptime": "12345.6 1.0",
                     "/proc/meminfo": "MemTotal: 1740000 kB\n"
                                      "MemAvailable: 1660000 kB",
                     "/proc/mounts": "/dev/%s / ext4 rw 0 0" % (
                         "mmcblk1p1" if linux_on_card else "mmcblk0p50") + (
                         "\n/dev/mmcblk1p2 /mnt/sd vfat rw 0 0"
                         if mounted and linux_on_card else
                         "\n/dev/mmcblk1p1 /mnt/sd vfat rw 0 0" if mounted
                         else ""),
                     "/sys/block/mmcblk0/device/type": "MMC"}.items():
            write(self.root, p, v)
        if sd:
            write(self.root, "/sys/block/mmcblk1/device/type", "SD")
            write(self.root, "/sys/block/mmcblk1/mmcblk1p1/size", 62333952)
            if linux_on_card:
                write(self.root, "/sys/block/mmcblk1/mmcblk1p2/size", 9999999)
        self.wpa = FakeWpa(self.root + "/run/wpa_supplicant/wlan0")
        self.wpa.start()
        write(self.root, "/root/Books/notes.txt", "hello")
        self.epdd = self.dash = None
        self.out = open(self.dir + "/dash.log", "w+")

    def start_epdd(self):
        self.epdd = subprocess.Popen([self.build + "/c69-epdd", "--sim"],
                                     env=self.env, stderr=subprocess.DEVNULL)
        self.until(lambda: os.path.exists(self.sock))

    def start_dash(self):
        self.dash = subprocess.Popen([self.build + "/c69-dashboard"],
                                     env=self.env, stdout=self.out,
                                     stderr=self.out)
        self.until(lambda: os.path.exists(self.panel))
        self.in_fd = os.open(self.fifo, os.O_RDWR)
        time.sleep(.5)

    def until(self, f, timeout=5):
        end = time.time() + timeout
        while time.time() < end:
            if f():
                return True
            time.sleep(.02)
        raise AssertionError("timed out waiting")

    def ev(self, *events):
        os.write(self.in_fd, b"".join(struct.pack("qqHHi", 0, 0, *e)
                                      for e in events))

    def press(self, *names, hold=0):
        for n in names:
            self.ev((1, KEY[n], 1), (0, 0, 0))
            if hold:
                time.sleep(hold)
            self.ev((1, KEY[n], 0), (0, 0, 0))
            time.sleep(.01)
        time.sleep(.2)

    def tap(self, x, y):
        self.ev((3, 47, 0), (3, 57, 5), (3, 53, x * 1448 // W),
                (3, 54, y * 1072 // H), (0, 0, 0))
        time.sleep(.05)
        self.ev((3, 57, -1), (0, 0, 0))
        time.sleep(.2)

    def pixels(self):
        with open(self.panel, "rb") as f:
            return f.read()[-W * H:]

    def shot(self, path):
        shutil.copy(self.panel, path)

    def stop(self):
        for p in (self.dash, self.epdd):
            if p and p.poll() is None:
                p.send_signal(signal.SIGTERM)
                p.wait(5)
        shutil.rmtree(self.dir)
