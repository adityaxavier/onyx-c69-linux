#!/bin/sh
# Run as root on the C69 (Alpine 3.25, aarch64), from this directory.
set -e
cd "$(dirname "$0")"
apk add koreader
install -d /usr/local/bin /usr/local/share/c69-reader/c69
install -m 755 bin/c69-reader /usr/local/bin/c69-reader
install -m 644 share/launch.lua share/index.lua /usr/local/share/c69-reader/
install -m 644 share/c69/*.lua /usr/local/share/c69-reader/c69/
[ -e /etc/c69-reader.conf ] || install -m 644 c69-reader.conf /etc/c69-reader.conf
mkdir -p /root/Books
echo "Done. Copy books to /root/Books and run c69-reader (c69-epdd must be running)."
