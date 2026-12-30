#!/bin/bash
# Builds the live image: bash build.sh WORKDIR -> WORKDIR/c69-live.img
# Needs the same packages as ../test-image/build.sh, plus python3 and dpkg.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?usage: build.sh WORKDIR}"; W=$(cd "$1" && pwd); R=$W/live-root
rm -rf "$R" "$W/debroot"; mkdir -p "$W/debroot"; cp -r "$HERE/root" "$R"
mkdir -p "$R"/{dev,sbin,lib/aarch64-linux-gnu,lib/firmware/ath10k/WCN3990/hw1.0}
[ -d "$W/port" ] || git clone -q https://github.com/AkzXrated/onyx-c69-linux "$W/port"
if [ ! -f "$W/busybox/ok" ]; then echo "run ../test-image/build.sh $W first"; exit 1; fi
cp "$W/busybox/busybox" "$R/bin/busybox"; ln -s busybox "$R/bin/sh"

python3 -I "$HERE/debs.py" "$W/debs" dropbear-bin iw wpasupplicant rmtfs tqftpserv wireless-regdb > "$W/debs.list"
while read -r f; do dpkg-deb -x "$f" "$W/debroot"; done < "$W/debs.list"
D=$W/debroot
for b in dropbear dropbearkey iw wpa_supplicant wpa_cli rmtfs tqftpserv; do
    cp -L "$(find "$D/usr/sbin" "$D/usr/bin" "$D/sbin" -name $b 2>/dev/null | head -1)" "$R/sbin/$b"
done
# Copy exactly the libraries those programs need.
todo=("$R"/sbin/*)
while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    for so in $(aarch64-linux-gnu-readelf -d "$f" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
        t=$R/lib/aarch64-linux-gnu/$so
        [ -e "$t" ] && continue
        s=$(find "$D" -name "$so" | head -1); [ -n "$s" ] || { echo "missing $so"; exit 1; }
        cp -L "$s" "$t"; todo+=("$t")
    done
done
cp -L "$(find "$D" -name ld-linux-aarch64.so.1 | head -1)" "$R/lib/"
cp "$D"/lib/firmware/regulatory.db* "$R/lib/firmware/" 2>/dev/null || cp "$D"/usr/lib/firmware/regulatory.db* "$R/lib/firmware/"
curl -fsSL -o "$R/lib/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin" \
    https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/ath10k/WCN3990/hw1.0/qcm2290/firmware-5.bin
# One program for both: called as eink_dashboard it runs the port's program unchanged.
aarch64-linux-gnu-gcc -O2 -static -s -I"$W/port/scripts" -o "$R/sbin/c69-screentest" "$HERE/src/screentest.c" 2>/dev/null
ln -s c69-screentest "$R/sbin/eink_dashboard"
aarch64-linux-gnu-gcc -O2 -static -s -o "$R/sbin/rb_bl" "$W/port/scripts/rb_bl.c"
# Touch driver entry and test program from the dashboard.
UI=$HERE/../../c69-ui/kernel
cp "$UI/bin/c69-touch-test" "$R/sbin/touch-test"
# /mnt/project-files keeps no permission bits.
find "$R" -type d -exec chmod 755 {} +; find "$R" -type f -exec chmod 644 {} +
chmod 755 "$R/init" "$R"/bin/* "$R"/sbin/* "$R"/lib/ld-linux* "$R"/www/cgi-bin/* "$R/etc/udhcpc.sh"; chmod 600 "$R/etc/shadow"
echo 'nod /dev/console 0600 0 0 c 5 1' > "$W/dev.list"
DTS_APPEND="$UI/touch.dtsi" CONFIG_FRAGMENT="$UI/touch.fragment" \
KERNEL_PATCHES="$HERE/kernel/c69-screentest.patch" INITRAMFS="$R $W/dev.list" OUT="$W/c69-live.img" bash "$HERE/../test-image/build.sh" "$W"
