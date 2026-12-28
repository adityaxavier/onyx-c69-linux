#!/bin/sh
# Run as root on the C69 (Alpine, aarch64), from the unpacked folder.
#   ./install.sh            install and start
#   ./install.sh --remove   undo everything it changed
set -e
cd "$(dirname "$0")"
bin=/usr/local/bin
old=$bin/eink_dashboard

if [ "$(id -u)" != 0 ]; then
	echo "Run this as root." >&2
	exit 1
fi

if [ "$1" = --remove ]; then
	for s in c69-dashboard c69-epdd; do
		rc-service $s stop || true
		rc-update del $s default || true
		rm -f /etc/init.d/$s
	done
	rm -f $bin/c69-epdd $bin/c69-dashboard $bin/c69-epdctl $bin/c69-touch-test \
		/usr/local/lib/libc69epd.so
	[ -e $old.before-c69 ] && mv $old.before-c69 $old
	for f in /etc/wpa_supplicant.conf /etc/wpa_supplicant/wpa_supplicant.conf; do
		[ -e "$f.before-c69" ] &&
			echo "Kept $f with its networks; the original is $f.before-c69"
	done
	echo "Removed. /etc/c69 and Bluetooth (bluez, /etc/modules) were kept."
	exit 0
fi

[ "$(uname -m)" = aarch64 ] || { echo "This is for the C69 itself." >&2; exit 1; }
if [ ! -e /dev/tps6518x ]; then
	echo "No /dev/tps6518x: this needs the port's v28 kernel or newer." >&2
	exit 1
fi

install -d $bin /usr/local/lib /etc/c69
for s in c69-dashboard c69-epdd; do
	[ -e /etc/init.d/$s ] && rc-service $s stop || true
done
install -m 755 bin/c69-epdd bin/c69-dashboard bin/c69-epdctl \
	bin/c69-touch-test $bin/
install -m 755 bin/libc69epd.so /usr/local/lib/
install -m 755 c69-epdd.initd /etc/init.d/c69-epdd
install -m 755 c69-dashboard.initd /etc/init.d/c69-dashboard

# The port's own status card runs at boot and from cron, and switches the
# display off when it ends, even while something else is using it.
if [ -e $old ] && [ ! -e $old.before-c69 ]; then
	mv $old $old.before-c69
	printf '#!/bin/sh\n# Replaced by c69-dashboard.\nexit 0\n' > $old
	chmod 755 $old
fi

# Let the dashboard talk to wpa_supplicant and let it save networks.
reboot_needed=
for f in /etc/wpa_supplicant.conf /etc/wpa_supplicant/wpa_supplicant.conf; do
	[ -e "$f" ] || continue
	add=
	grep -q '^[[:space:]]*ctrl_interface=' "$f" ||
		add="ctrl_interface=/run/wpa_supplicant
"
	grep -q '^[[:space:]]*update_config=1' "$f" || add="${add}update_config=1
"
	[ -n "$add" ] || continue
	[ -e "$f.before-c69" ] || cp -p "$f" "$f.before-c69"
	# Written in place, so that the file keeps its owner and mode.
	rest=$(cat "$f")
	printf '%s%s\n' "$add" "$rest" > "$f"
	reboot_needed=1
done

# Bluetooth needs bluetoothd and a kernel built with bluetooth.fragment. The
# rest works without them, and the Bluetooth screen says what is missing.
if [ ! -e /etc/init.d/bluetooth ] && command -v apk >/dev/null; then
	apk add bluez || echo "Could not install bluez. Later: apk add bluez"
fi
if [ -e /etc/init.d/bluetooth ]; then
	if modprobe hci_uart 2>/dev/null; then
		grep -qx hci_uart /etc/modules 2>/dev/null ||
			echo hci_uart >> /etc/modules
		rc-update add modules boot
	else
		echo "This kernel has no Bluetooth yet."
	fi
	for s in dbus bluetooth; do
		rc-update add $s default
		rc-service $s start || true
	done
fi

rc-update add c69-epdd default
rc-update add c69-dashboard default
rc-service c69-epdd start
rc-service c69-dashboard start
echo "Installed. The dashboard should be on the screen."
[ -z "$reboot_needed" ] || echo "Restart once so the Wi-Fi screen works."
