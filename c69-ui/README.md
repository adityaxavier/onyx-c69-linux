# c69-ui

Dashboard and shared display layer for Linux on the Onyx Boox C69HD, on top of
[AkzXrated/onyx-c69-linux](https://github.com/AkzXrated/onyx-c69-linux).

**Not yet run on a real C69.** The scan data matches the port's own
hardware-verified code word for word, and the rest passes on a simulated panel,
natively and as the ARM build under emulation.

![Screens](docs/screens.png)

| Part | What it does |
| --- | --- |
| `c69-epdd` | The only program that touches the panel. Apps draw 8-bit grey into shared memory and ask for a refresh; the app that connected last is on screen, and the one below returns when it exits. |
| `c69-dashboard` | The library as a shelf of covers, and a menu with files, web browser, Wi-Fi, Bluetooth, storage, battery, settings and power. |
| `libc69epd.so`, `include/c69_epd.h` | For other apps. The header describes the protocol. |
| `c69-epdctl` | `clear`, `pattern` and `show FILE.pgm`, for testing the panel alone. |

## Buttons

Page up and page down move, the centre button opens, holding it goes back, and
power opens the power menu. On the keyboard, holding a page button moves up or
down a row. Touch works too once the kernel has a driver for it: include
`kernel/touch.dtsi` in the device tree and merge `kernel/touch.fragment`. The
values come from the stock firmware's device tree and from taps on a C69HD.
`c69-touch-test` checks touch over SSH and needs no working screen.
Bluetooth keyboards and page turners work like the buttons.

If `/usr/local/sbin/c69-boot available` succeeds, which means that Linux sits in
the recovery partition, the power menu also offers to start Android.

## Files

The Files screen opens books and pictures in the reader and web pages in the
browser. It copies, moves, renames and deletes, but only in `/root` ("My
files", `home=` in `/etc/c69/dashboard.conf`) and on the SD card. The rest of
the system can only be looked at.

Linux may run from the first partition of the card, with a second one for
books: Storage and Files then never offer to remove or mount the first.

## Bluetooth

It uses BlueZ. The kernel needs `kernel/bluetooth.dtsi` and
`kernel/bluetooth.fragment`, and `/lib/firmware/qca/` needs `cmbtfw12.tlv`,
`cmbtfw13.tlv` and `cmnv1*.bin` from linux-firmware. Not yet tried on a reader.
If the chip has no address of its own, the dashboard makes one up once and keeps
it in `/etc/c69/bt-address`. There is no sound system, so headphones and
speakers have nothing to play.

## Install

Copy `c69-ui-arm64.tar.gz` to the device, unpack it and run `./install.sh` as
root. It needs the port's v28 kernel or newer. It replaces the port's
`eink_dashboard` status card and adds two lines to `wpa_supplicant.conf`, both
with backups. `./install.sh --remove` puts the status card back.

For a careful first run, start only the display and look at one picture:

    /usr/local/bin/c69-epdd &
    c69-epdctl pattern

It should show a frame along all four edges, an L at the top left and a grey
ramp. The daemon refuses to switch the panel on if the display mode is not the
one the port uses.

## Build

LVGL v9.6.1 and dbus 1.14 (only its library) next to this folder. For dbus, in
an empty build folder per target, `CC` and `--host` as below for the reader:

    ../dbus-1.14.10/configure --disable-shared --enable-static --disable-tests \
        --disable-systemd --without-x EXPAT_CFLAGS=' ' EXPAT_LIBS=' '
    make -C dbus libdbus-1.la

Then, with `DBUS=` the build folder and `DBUS_SRC=` the source folder added to
each `make`:

    make LVGL=../lvgl                 # native, for the simulator
    make check LVGL=../lvgl           # tests
    pip install ziglang==0.13.0
    make LVGL=../lvgl O=build-arm64 CFLAGS=-O2 LDFLAGS='-s -Wl,--gc-sections' \
         CC='python3 -m ziglang cc -target aarch64-linux-musl' \
         AR='python3 -m ziglang ar'

The programs are static, so they do not depend on Alpine packages.

## Simulator

    export C69_EPD_SOCK=/tmp/c69/display.sock C69_EPD_SIM_OUT=/tmp/c69/panel.pgm
    build/c69-epdd --sim

`panel.pgm` is what the glass shows, rewritten after every refresh, at about
the real speed. `C69_EPD_SIM_FAST=1` removes the waiting.
`tests/harness.py` adds a made-up device, Wi-Fi and buttons for the dashboard.

## Known limits

- Black and white only; greys are dithered. Real greyscale needs the panel's
  waveform and would change only `epdd/`.
- Battery percentage is estimated from voltage, because the port has no fuel
  gauge driver.
- No company (EAP) or hidden Wi-Fi networks.
- The time zone is a fixed offset, without automatic summer time.

## Licence

GPL-2.0-only; the panel timing comes from the port, which is GPL-2.0. LVGL is
MIT, libdbus is GPL-2.0-or-later (or AFL-2.1). The Inter and Font Awesome fonts are under the SIL Open Font License 1.1.
