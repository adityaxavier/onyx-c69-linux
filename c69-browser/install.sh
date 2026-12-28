#!/bin/sh
# Run as root on the C69 (Alpine, aarch64), from the unpacked folder.
#   ./install.sh            install; needs Wi-Fi, downloads Chromium
#   ./install.sh --remove   undo it, including cookies and other browsing data
set -e
cd "$(dirname "$0")"
lib=/usr/local/lib/c69-browser
data=/var/lib/c69-browser

if [ "$(id -u)" != 0 ]; then
	echo "Run this as root." >&2
	exit 1
fi

if [ "$1" = --remove ]; then
	rm -rf "$lib" "$data"
	rm -f /usr/local/bin/c69-browser
	deluser c69web 2>/dev/null || true
	apk del .c69-browser
	echo "Removed. Bookmarks in /root/.config/c69-browser were kept."
	exit 0
fi

[ "$(uname -m)" = aarch64 ] || { echo "This is for the C69 itself." >&2; exit 1; }
if ! apk add -t .c69-browser chromium-headless-shell font-noto \
	font-noto-devanagari font-noto-emoji; then
	echo "Is the community repository enabled in /etc/apk/repositories?" >&2
	exit 1
fi

# Chromium gets an account that owns nothing but its own data.
grep -q '^c69web:' /etc/group || addgroup -S c69web
grep -q '^c69web:' /etc/passwd ||
	adduser -S -D -H -h "$data" -s /sbin/nologin -G c69web c69web
install -d -m 700 -o c69web -g c69web "$data" "$data/inbox"
install -d /usr/local/bin "$lib"
install -m 755 bin/c69-browser /usr/local/bin/
install -m 755 bin/c69-browser-ui "$lib/"
[ -e /etc/c69-browser.conf ] || install -m 644 c69-browser.conf /etc/
echo "Installed. Start it with c69-browser, or from the dashboard."
