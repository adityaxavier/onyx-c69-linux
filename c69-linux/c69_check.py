#!/usr/bin/env python3
"""Read-only check: does this Boox C69HD match the unit used by onyx-c69-linux?

Run on a computer with `adb` installed, with the reader running its normal
Android, USB debugging switched on and the USB cable plugged in:

    python3 c69_check.py             # everything readable from Android
    python3 c69_check.py --fastboot  # reader already sitting in fastboot mode

It only reads. It never flashes, erases, unlocks, reboots or changes a setting.
Serial numbers and MAC addresses are not collected, so the report can be shared.
"""
import re
import shutil
import subprocess
import sys

MATCH, DIFF, UNKNOWN = "MATCH", "DIFFERENT", "UNKNOWN"
rows = []


def run(cmd):
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=40)
    except subprocess.TimeoutExpired:
        return ""
    return p.stdout.decode("utf-8", "replace").replace("\r", "").strip()


def sh(command):
    """One adb shell command. Output of a refused or missing file becomes ''."""
    out = run(["adb", "shell", "( " + command + " ) 2>/dev/null"])
    return "" if re.search(r"Permission denied|No such file|not found", out) else out


def prop(name):
    return sh("getprop " + name)


def check(label, got, want, note="", shown=None):
    """want: regex that must match the whole value, case ignored."""
    if not got:
        state = UNKNOWN
    else:
        state = MATCH if re.fullmatch(want, got, re.I | re.S) else DIFF
    rows.append((state, label, shown or got or "could not read", note))


def android():
    state = run(["adb", "get-state"])
    if state != "device":
        sys.exit("No reader found over adb (adb said: %s).\n"
                 "Turn on USB debugging on the reader, plug it in and accept the "
                 "prompt on its screen." % (state.splitlines()[-1] if state else "nothing"))

    check("Model", prop("ro.product.model"), r"C69_M_STAR",
          "the repo supports only this model name")
    check("Platform", prop("ro.board.platform"), r"bengal")
    check("Firmware build", prop("ro.build.display.id") or prop("ro.build.fingerprint"),
          r".*2023-07-20_17-44_3\.2\.2-bridge_1d80e860a.*",
          "a different build can carry a different dtbo, so compare its hash first")
    check("Stock kernel", sh("uname -r"), r"4\.19\.157-perf.*")
    check("Active slot", prop("ro.boot.slot_suffix"), r"_a",
          "the repo's steps assume slot A")
    check("Bootloader lock (0 = unlocked)", prop("ro.boot.flash.locked"), r"0",
          "if locked, nothing here can be booted yet")
    check("Verified boot state", prop("ro.boot.verifiedbootstate"), r"orange")

    mem = re.search(r"MemTotal:\s+(\d+)", sh("cat /proc/meminfo"))
    kb = int(mem.group(1)) if mem else 0
    check("RAM", "2 GB" if 1_700_000 < kb < 2_100_000 else ("%d kB" % kb if kb else ""),
          r"2 GB", shown="%d kB" % kb if kb else None)

    parts = sh("cat /proc/partitions")
    size = re.search(r"\s(\d+)\s+mmcblk0$", parts, re.M)
    check("eMMC size (kB)", size.group(1) if size else "", r"15335424",
          "a different size means different partition offsets")
    check("eMMC model", sh("cat /sys/block/mmcblk0/device/name"), r"MMC16G",
          "a different vendor is fine on its own")

    inputs = sh("getevent -pl") or sh("getevent -p")
    names = re.findall(r'name:\s+"([^"]+)"', inputs)
    check("Touch controller", next((n for n in names if "fts" in n.lower()), ", ".join(names)),
          r"fts_ts", "FocalTech; the repo has no touch support yet either way")
    check("Page buttons", "gpio-keys" if "gpio-keys" in names else ", ".join(names), r"gpio-keys")

    i2c = ""
    for path in sh("ls /sys/bus/i2c/devices").split():
        if re.fullmatch(r"\d+-\d{4}", path):
            i2c += "%s=%s\n" % (path, sh("cat /sys/bus/i2c/devices/%s/name" % path))

    def chip(addr, pattern):
        for dev, name in re.findall(r"(\d+-00%s)=(.*)" % addr, i2c):
            if re.search(pattern, name, re.I):
                return name
        return ", ".join(n for _, n in re.findall(r"(\d+-00%s)=(.*)" % addr, i2c))

    check("E-ink power chip (I2C 0x68)", chip("68", "tps6518"), r".*tps6518.*")
    check("FPGA chip id", sh("cat /sys/class/ebc/chipid || cat /sys/class/ebc/*/chipid"),
          r".*43402b41.*",
          "stock firmware also knows an mxo1300 board, which the repo does not drive")
    vcom = sh("cat /sys/class/ebc/vcom_value || cat /onyxconfig/com.android.vcom")
    rows.append(("NOTE" if vcom else UNKNOWN, "Panel VCOM", vcom or "could not read",
                 "differs per panel; write your value down (the repo's unit has 164)"))


def fastboot():
    text = run(["fastboot", "getvar", "all"])
    if "getvar" not in text and "(bootloader)" not in text:
        sys.exit("No reader found in fastboot mode.")

    def var(name):
        m = re.search(r"^\(bootloader\)[ \t]*%s:[ \t]*(\S.*)$" % re.escape(name),
                      text, re.M)
        return m.group(1).strip() if m else ""

    # Android has its own "fastboot" that answers the same commands but cannot
    # boot an image from memory.
    if var("is-userspace") == "yes" or var("product").lower() == "c69":
        sys.exit("This is Android's own fastboot mode, not the bootloader's.\n"
                 "It cannot start the test image. Run `fastboot reboot` to go back to "
                 "Android,\nthen enter the bootloader with the buttons.")

    check("Unlocked", var("unlocked"), r"yes")
    check("Product", var("product"), r"bengal")
    check("Variant", var("variant"), r".*EMMC.*")
    check("Active slot", var("current-slot"), r"a")
    check("Slot A marked good", var("slot-successful:a"), r"yes")
    for part, size in (("boot_a", "6000000"), ("dtbo_a", "1800000"),
                       ("super", "100000000"), ("modem_a", "b400000"),
                       ("userdata", "2167dbe00")):
        check("Size of " + part, var("partition-size:" + part), r"\s*0x0*%s" % size,
              "a different size means a different partition layout")


def main():
    tool = "fastboot" if "--fastboot" in sys.argv[1:] else "adb"
    if not shutil.which(tool):
        sys.exit("`%s` is not installed (it is part of Android platform-tools)." % tool)
    fastboot() if tool == "fastboot" else android()

    print("C69HD hardware check, %s mode\n" % tool)
    for state, label, value, note in rows:
        print("%-9s  %-31s %s" % (state, label, value))
        if note and state != MATCH:
            print("%-9s  %-31s   (%s)" % ("", "", note))
    count = {s: sum(r[0] == s for r in rows) for s in (MATCH, DIFF, UNKNOWN)}
    print("\n%d match, %d different, %d could not be read" %
          (count[MATCH], count[DIFF], count[UNKNOWN]))
    print("Items that could not be read are unanswered, not passed.")


if __name__ == "__main__":
    main()
