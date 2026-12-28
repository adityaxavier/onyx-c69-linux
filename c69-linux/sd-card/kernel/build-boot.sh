#!/bin/bash
# Builds the start-up image: bash build-boot.sh WORKDIR -> WORKDIR/c69-card-boot.img
# and WORKDIR/modules (Bluetooth), which build-card.sh puts on the card.
# Needs what ../../test-image/build.sh and ../../live-image/build.sh need, both run once.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd); L=$HERE/../live-image; UI=$HERE/../../c69-ui/kernel
W=$(cd "${1:?usage: build-boot.sh WORKDIR}" && pwd); R=$W/boot-root
rm -rf "${W:?}/boot-root" "${W:?}/boot-debs" "${W:?}/modules"; mkdir -p "$W/boot-debs"; cp -r "$HERE/boot" "$R"
mkdir -p "$R"/{dev,sbin,lib/aarch64-linux-gnu}
cp "$W/busybox/busybox" "$R/bin/busybox"; ln -s busybox "$R/bin/sh"
python3 -I "$L/debs.py" "$W/debs" dropbear-bin wireless-regdb > "$W/boot-debs.list"
while read -r f; do dpkg-deb -x "$f" "$W/boot-debs"; done < "$W/boot-debs.list"
D=$W/boot-debs
cp -L "$(find "$D" -name dropbear -type f -perm -1 | head -1)" "$R/sbin/dropbear"
todo=("$R/sbin/dropbear")
while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    for so in $(aarch64-linux-gnu-readelf -d "$f" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
        t=$R/lib/aarch64-linux-gnu/$so; [ -e "$t" ] && continue
        s=$(find "$D" -name "$so" | head -1); [ -n "$s" ] || { echo "missing $so"; exit 1; }
        cp -L "$s" "$t"; todo+=("$t")
    done
done
cp -L "$(find "$D" -name ld-linux-aarch64.so.1 | head -1)" "$R/lib/"
# The Wi-Fi rules are read once, before the card is mounted.
mkdir -p "$R/lib/firmware"; cp -L "$(find "$D" -name regulatory.db | head -1)" "$(find "$D" -name regulatory.db.p7s | head -1)" "$R/lib/firmware/"
find "$R" -type d -exec chmod 755 {} +; find "$R" -type f -exec chmod 644 {} +
chmod 755 "$R/init" "$R"/bin/* "$R"/sbin/* "$R"/lib/ld-linux* "$R"/www/cgi-bin/*; chmod 600 "$R/etc/shadow"
echo 'nod /dev/console 0600 0 0 c 5 1' > "$W/dev.list"
DTS_APPEND="$UI/touch.dtsi $UI/bluetooth.dtsi" TRIM_MODULES=1 \
CONFIG_FRAGMENT="$UI/touch.fragment $UI/bluetooth.fragment $HERE/kernel/sd.fragment" \
KERNEL_PATCHES="$L/kernel/c69-screentest.patch $HERE/kernel/c69-second-resync.patch" \
INITRAMFS="$R $W/dev.list" OUT="$W/c69-card-boot.img" bash "$HERE/../test-image/build.sh" "$W"
make -s -C "$W/linux-6.19.14" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- INSTALL_MOD_STRIP=1 INSTALL_MOD_PATH="$W/modules" modules_install
