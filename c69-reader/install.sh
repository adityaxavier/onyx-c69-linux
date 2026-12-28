#!/bin/sh
# Run as root on the C69 (Alpine 3.25, aarch64), from this directory.
set -e
cd "$(dirname "$0")"
version=v2026.07.1
sha256=68b399a99a88bf3f036f5e8b67d043215a28e11d375cf0823900aef7b1523a0b
url=https://github.com/koreader/koreader/releases/download/$version/koreader-linux-arm64-$version.tar.xz
dir=/usr/lib/koreader

# Loads the libraries that Alpine's package gets wrong, see README.md.
runs() {
    [ -x $dir/luajit ] && (cd $dir && ./luajit -e \
        'require("setupkoenv") require("ffi/harfbuzz") require("ffi/mupdf")') >/dev/null 2>&1
}

if ! runs; then
    if [ ! -e /lib/ld-linux-aarch64.so.1 ]; then
        echo "KOReader's own release needs glibc's libraries next to Alpine's musl." >&2
        echo "The SD card image (c69-linux/sd-card) has them; see README.md." >&2
        exit 1
    fi
    echo "Getting KOReader $version (28 MB)"
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    wget -O "$tmp/ko.tar.xz" "$url"
    echo "$sha256  $tmp/ko.tar.xz" | sha256sum -c >/dev/null
    tar xJf "$tmp/ko.tar.xz" -C "$tmp"
    if apk info -e koreader >/dev/null 2>&1; then
        echo "Removing Alpine's koreader package, which cannot run on this processor"
        apk del koreader
    fi
    # Settings and reading progress are in /root/.config/koreader, not here.
    rm -rf $dir
    mv "$tmp/lib/koreader" $dir
    runs || { echo "KOReader was installed but does not start. Try: cd $dir && ./luajit reader.lua" >&2; exit 1; }
fi

install -d /usr/local/bin /usr/local/share/c69-reader/c69
install -m 755 bin/c69-reader /usr/local/bin/c69-reader
install -m 644 share/launch.lua share/index.lua /usr/local/share/c69-reader/
install -m 644 share/c69/*.lua /usr/local/share/c69-reader/c69/
[ -e /etc/c69-reader.conf ] || install -m 644 c69-reader.conf /etc/c69-reader.conf
mkdir -p /root/Books
echo "Done. Copy books to /root/Books and run c69-reader (c69-epdd must be running)."
