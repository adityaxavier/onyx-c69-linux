# c69-reader

KOReader on the Onyx Boox C69HD under mainline Linux and Alpine. It uses
KOReader's own unmodified ARM64 release and adds what that lacks for this device:

| File | Does |
| --- | --- |
| `bin/c69-reader` | Launcher. The dashboard runs it and takes the screen back when it exits. |
| `share/launch.lua` | Hands KOReader our device module, so nothing in the package is patched. |
| `share/c69/framebuffer.lua` | Draws through `c69-epdd` (protocol: `c69_epd.h`, version 1). |
| `share/c69/evdev.lua` | Reads keys and touch. Finds devices by what they can do, not by number. |
| `share/c69/buttons.lua` | Makes all of KOReader usable with three keys. |
| `share/c69/zoom.lua` | Text size and zoom: the panel for the buttons, pinching and dragging. |
| `share/c69/pinch.lua` | Recognises slow pinches and those with a resting thumb, which KOReader misses. |
| `share/c69/wrap.lua` | Changes one of KOReader's modules while it loads. |
| `share/index.lua` | `c69-reader --index`: finds the files and draws their covers for the dashboard's Shelf. |
| `share/c69/fromshelf.lua` | For a file opened from the Shelf: closing it ends the reader, and page keys go to the next picture. |
| `share/c69/docsettings.lua` | Opens pictures and comics one whole page at a time. |
| `share/c69/powerd.lua` | Battery level, from the voltage: the kernel has no fuel gauge yet. |

## Install

The SD card image (`c69-linux/sd-card`) comes with everything. To update the
reader on it, as root on the device:

    ./install.sh
    c69-reader                    # book list
    c69-reader /root/Books/x.epub # one book

EPUB, PDF, comics (CBZ) and pictures (PNG, JPG, GIF, WebP, TIFF) are tested.

**Do not use Alpine's `koreader` package.** It is compiled for the processor of
Alpine's build server and stops with "Illegal instruction" on the C69's
Cortex-A53. `install.sh` therefore gets KOReader's own release, if there is no
working one in `/usr/lib/koreader` yet, and removes the package. The release
needs glibc's libraries in `/lib/aarch64-linux-gnu`, next to Alpine's musl. The
SD card image has them; `build-card.sh` there shows which.

The Shelf in c69-ui runs `c69-reader --index` by itself. It looks in the Books
folder and in `C69_SHELF_DIRS` (default `/mnt/sd`, several separated by `:`) and
keeps covers in `/var/cache/c69-shelf`.

`c69-epdd` (from c69-ui) must be running. Settings: `/etc/c69-reader.conf`.
On SIGTERM the reader saves the reading position and exits. Books, by default, are in `/root/Books`; KOReader's own data is in
`/root/.config/koreader`.

## Keys

| Key | In a book | Everywhere else |
| --- | --- | --- |
| Page up / down | turn the page | previous / next item |
| ... held | keeps turning, if the kernel repeats keys | previous / next page of a list; up / down on the keyboard |
| Centre | size panel: larger / smaller text or zoom, contents, layout, menu, close | select |
| ... held | font and layout panel; a picture: close it | back; in the book list: exit |
| Both page keys | close the book, back to the Shelf | menu |
| Power | sleep / wake | sleep / wake |
| ... held 3 s | power off | power off |

In the size panel the page keys move and the centre key presses. Holding the
centre key closes it. The page keys go through a zoomed page piece by piece
before they turn it.

## Touch

KOReader's normal touch interface: tap to turn the page, tap the upper edge for
the menu and the lower edge for the layout panel. In addition:

- Pinch or spread two fingers: text size in a book, zoom in a PDF, comic or
  picture. The change shows when a finger lifts.
- Drag with one finger to move a zoomed page. At its edge a sideways swipe
  turns the page.

The keys do the same with and without touch.

## Tests

`tests/run.py` runs the real KOReader against a stand-in for `c69-epdd`, with
simulated keys and touch. It needs python3 with numpy and Pillow, and KOReader's
Linux release from GitHub unpacked somewhere:

    KOREADER_DIR=.../lib/koreader tests/run.py --shots /tmp/shots
    KOREADER_DIR=.../lib/koreader tests/run.py --runner "qemu-aarch64 -cpu cortex-a53 -L /usr/aarch64-linux-gnu"

Keep `-cpu cortex-a53`: the emulator's default processor hides programs that the
C69 cannot run.

Add `--epdd .../c69-ui/sim-x86_64/c69-epdd` for the real display service in its
simulator mode, and `--dashboard .../c69-dashboard` to also open a
book from the real dashboard's Shelf and come back.

## Not verified

Nothing here has run on a C69 yet. Tested with KOReader v2026.07.1 for x86-64,
and for ARM64 on an emulated Cortex-A53.

License: AGPL-3.0-or-later, as KOReader.
