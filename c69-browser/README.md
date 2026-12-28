# c69-browser

A web browser for the Onyx Boox C69HD under mainline Linux and Alpine. The
engine is Alpine's own `chromium-headless-shell` package, unmodified, so sites
work as in Chrome and security updates come with `apk upgrade`. This folder
adds a small front end that shows Chromium's pages through `c69-epdd` and
steers it with the buttons, touch and an on-screen keyboard.

**Not yet run on a real C69.** Tested with the simulated panel and Chromium 159
on a PC; the ARM build of the front end passes the same tests under emulation.
Alpine's own ARM build of Chromium has not been run.

![Start screen, page with a link picked, menu, address entry](docs/screens.png)

## Why Chromium

| Looked at | Result |
| --- | --- |
| Chromium | In Alpine for aarch64, has a mode without any window, runs today's sites |
| NetSurf | Tiny and has a framebuffer version, but its limited JavaScript breaks many sites |
| WebKitGTK, Qt WebEngine | In Alpine, but need a Wayland or X display, which the C69 does not have |
| WPE WebKit | Made for this kind of use, but not in Alpine 3.25 |
| EinkBro | A good E-Ink browser, but for Android only |

## Use

| Key | On a page | Picking a link | Lists and keyboard |
| --- | --- | --- | --- |
| Page up / down | one screen up / down | previous / next link | move |
| Centre | pick a link | open it | choose |
| ... held | menu | back to the page | back |

With touch: tap links, flick to turn the page, drag slowly to scroll a little,
swipe right to go back. The menu has bookmarks, text size, and "Save page to
your books", which makes a PDF for the reader. Downloaded books go to the
reader's folder, everything else to `/root/Downloads`.

Animations are cut short, and a page that never stops moving is refreshed only
every five seconds.

## Install

Needs `c69-ui` and Wi-Fi. Enable the community repository in
`/etc/apk/repositories`, unpack `c69-browser.tar.gz` on the device, then as root:

    ./install.sh
    c69-browser                  # start screen
    c69-browser wikipedia.org    # an address, words to search for, or a file

Settings: `/etc/c69-browser.conf`. `./install.sh --remove` undoes it.

Chromium runs as its own account, `c69web`, with its sandbox on, and can read
neither the books nor the bookmarks. The front end hands files over. As on phones with
little memory, different sites may share one process.

## Build and test

LVGL v9.6.1 next to the repository, and `../c69-ui`:

    make LVGL=../../lvgl
    useradd c69web                # once, if you are root
    make check LVGL=../../lvgl ENGINE=/path/to/chrome-headless-shell
    make LVGL=../../lvgl O=build-arm64 CFLAGS=-O2 LDFLAGS='-s -Wl,--gc-sections' \
         CC='python3 -m ziglang cc -target aarch64-linux-musl' \
         AR='python3 -m ziglang ar'

`make check` uses `../c69-ui/build/c69-epdd`, the native build of c69-ui.

## Known limits

- One page at a time. New windows open on top; going back closes them.
- No sound, video is a slide show, and no camera or file upload.
- No password manager. Sign-ins are kept until you clear browsing data.
- Local `.html` files are shown without the pictures lying next to them.
- Titles in scripts the interface font lacks are replaced by the address. Pages
  themselves can show them.
- The on-screen keyboard has no accented letters; letters typed on a Bluetooth
  keyboard are not passed on yet.

## Licence

GPL-2.0-only. LVGL and cJSON are MIT, Font Awesome is under the SIL Open Font
License 1.1. Chromium is installed separately, under its own licences.
