#!/bin/bash
# Builds the SD card image: bash build-card.sh WORKDIR -> WORKDIR/c69-card.img.gz
# Run as root after kernel/build-boot.sh. Needs curl, qemu-user-static with
# binfmt (F flag), e2fsprogs, fdisk, zstd, pigz, dpkg.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); P=$HERE/../..
W=$(cd "${1:?usage: build-card.sh WORKDIR}" && pwd); R=$W/card-root; C=$W/apk
CDN=https://cdn.alpinelinux.org/v3.25
FS_MIB=1500 PART_MIB=5120
KOVER=v2026.07.1 KOSHA=68b399a99a88bf3f036f5e8b67d043215a28e11d375cf0823900aef7b1523a0b
rm -rf "${W:?}/card-root"; mkdir -p "$R/etc/apk/keys" "$R/dev" "$C/cache"
if [ ! -x "$C/apk.static" ]; then
    v=$(curl -fsSL $CDN/main/x86_64/APKINDEX.tar.gz | tar xzO APKINDEX | awk 'BEGIN{RS="";FS="\n"}/(^|\n)P:apk-tools-static\n/{for(i=1;i<=NF;i++)if($i~/^V:/)print substr($i,3)}')
    curl -fsSL -o "$C/apk.apk" "$CDN/main/x86_64/apk-tools-static-$v.apk"
    tar xzOf "$C/apk.apk" sbin/apk.static > "$C/apk.static" 2>/dev/null; chmod 755 "$C/apk.static"
    k=$(curl -fsSL $CDN/main/x86_64/APKINDEX.tar.gz | tar xzO APKINDEX | awk 'BEGIN{RS="";FS="\n"}/(^|\n)P:alpine-keys\n/{for(i=1;i<=NF;i++)if($i~/^V:/)print substr($i,3)}')
    curl -fsSL -o "$C/keys.apk" "$CDN/main/x86_64/alpine-keys-$k.apk"
    mkdir -p "$C/keys"; tar xzf "$C/keys.apk" -C "$C/keys" usr/share/apk/keys 2>/dev/null
fi
cp "$C"/keys/usr/share/apk/keys/aarch64/* "$R/etc/apk/keys/"
[ -c "$R/dev/null" ] || mknod -m 666 "$R/dev/null" c 1 3
"$C/apk.static" --root "$R" --arch aarch64 --cache-dir "$C/cache" -X $CDN/main -X $CDN/community --initdb add \
    alpine-base busybox-extras kmod bash chromium-headless-shell font-noto font-noto-devanagari font-noto-emoji \
    bluez dbus dropbear wpa_supplicant wireless-regdb iw chrony rmtfs tqftpserv linux-firmware-qca \
    e2fsprogs e2fsprogs-extra sfdisk partx dosfstools > "$W/apk.log" 2>&1 || { tail "$W/apk.log"; exit 1; }
printf '%s/main\n%s/community\n' $CDN $CDN > "$R/etc/apk/repositories"

cp -r "$HERE/rootfs/." "$R/"
install -m 755 "$W/port/scripts/charge_hold.sh" "$R/usr/local/sbin/"
cp -r "$W/modules/lib/modules" "$R/lib/"; rm -f "$R"/lib/modules/*/{build,source}
F=$R/lib/firmware/ath10k/WCN3990/hw1.0; mkdir -p "$F" "$R/mnt/sd"
[ -s "$W/firmware-5.bin" ] || curl -fsSL --retry 5 -o "$W/firmware-5.bin" https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/ath10k/WCN3990/hw1.0/qcm2290/firmware-5.bin
cp "$W/firmware-5.bin" "$F/"
# Only the Bluetooth chip of this reader (WCN3950).
find "$R/lib/firmware/qca" ! -type d ! -name 'cmbtfw1*' ! -name 'cmnv1*' -delete
rmdir "$R"/lib/firmware/qca/*/ 2>/dev/null || true
# The kernel reads plain files only.
for f in "$R"/lib/firmware/qca/*.zst; do
    if [ -L "$f" ]; then t=$(readlink "$f"); ln -s "${t%.zst}" "${f%.zst}"; else zstd -dq "$f" -o "${f%.zst}"; fi
    rm "$f"
done

# Dashboard: the same files its install.sh puts in place on a running reader.
T=$W/card-pkgs; rm -rf "${W:?}/card-pkgs"; mkdir -p "$T"
tar xzf "$P/c69-ui/c69-ui-arm64.tar.gz" -C "$T"; U=$T/c69-ui
install -d "$R/usr/local/bin" "$R/usr/local/lib" "$R/etc/c69"
for f in "$U"/bin/*; do case $f in *.so) install -m 755 "$f" "$R/usr/local/lib/";; *) install -m 755 "$f" "$R/usr/local/bin/";; esac; done
for s in c69-epdd c69-dashboard; do install -m 755 "$U/$s.initd" "$R/etc/init.d/$s"; done
echo hci_uart >> "$R/etc/modules"

# KOReader's own ARM64 release. Alpine's package is compiled for its build
# server's processor and dies with "Illegal instruction" on this Cortex-A53.
# The release wants glibc, which sits next to Alpine's musl without touching it.
K=$W/koreader-$KOVER.tar.xz
[ -s "$K" ] || curl -fsSL -o "$K" https://github.com/koreader/koreader/releases/download/$KOVER/koreader-linux-arm64-$KOVER.tar.xz
echo "$KOSHA  $K" | sha256sum -c --quiet
mkdir -p "$T/ko" "$T/glibc"; tar xJf "$K" -C "$T/ko"; cp -r "$T/ko/lib/koreader" "$R/usr/lib/koreader"
python3 -I "$HERE/../live-image/debs.py" "$W/debs" libc6 libgcc-s1 libstdc++6 > "$W/glibc.list"
while read -r f; do dpkg-deb -x "$f" "$T/glibc"; done < "$W/glibc.list"
GL=$R/lib/aarch64-linux-gnu; mkdir -p "$GL"
for n in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 libresolv.so.2 \
    libnss_dns.so.2 libnss_files.so.2 libgcc_s.so.1 libstdc++.so.6; do
    cp -L "$(find "$T/glibc" -name "$n" | head -1)" "$GL/"
done
ln -s aarch64-linux-gnu/ld-linux-aarch64.so.1 "$R/lib/ld-linux-aarch64.so.1"

# Reader and browser: their own installers, with packages already in place.
printf '#!/bin/sh\n[ "$*" != "add koreader" ] || exit 0\nexec /sbin/apk --no-network "$@"\n' > "$R/usr/local/sbin/apk"; chmod 755 "$R/usr/local/sbin/apk"
for n in c69-reader c69-browser; do
    mkdir -p "$R/tmp/pkg"; tar xzf "$P/$n/$n.tar.gz" -C "$R/tmp/pkg"
    d=$(cd "$R/tmp/pkg" && dirname "$(find . -maxdepth 2 -name install.sh | head -1)")
    chroot "$R" /bin/sh -c "export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin; cd /tmp/pkg/$d && sh ./install.sh" > "$W/$n.log" 2>&1 || { tail "$W/$n.log"; exit 1; }
    rm -rf "${R:?}/tmp/pkg"
done
rm "$R/usr/local/sbin/apk"

chmod 755 "$R"/usr/local/sbin/* "$R"/etc/init.d/c69-*
# No screen consoles: the panel belongs to c69-epdd. No passwords at all.
sed -i 's/^tty/#tty/' "$R/etc/inittab"
sed -i 's/^root:[^:]*:/root:*:/' "$R/etc/shadow"; chmod 640 "$R/etc/shadow"
chmod 600 "$R/etc/wpa_supplicant/wpa_supplicant.conf"
en() { local l=$1; shift; mkdir -p "$R/etc/runlevels/$l"; for s; do [ -e "$R/etc/init.d/$s" ] || { echo "no service $s"; exit 1; }; ln -sf /etc/init.d/$s "$R/etc/runlevels/$l/$s"; done; }
en sysinit devfs dmesg
en boot modules hwclock sysctl hostname bootmisc c69-storage localmount networking loopback seedrng
en default c69-hw dropbear chronyd dbus bluetooth c69-epdd c69-dashboard
en shutdown killprocs mount-ro savecache
chroot "$R" /sbin/depmod "$(ls "$R/lib/modules")"
rm -rf "$R"/var/cache/apk/* "$R"/etc/dropbear/*key; find "$R/dev" -mindepth 1 -delete

I=$W/card.img; rm -f "$I"
truncate -s $((PART_MIB + 1))M "$I"
printf 'label: dos\nstart=2048, size=%s, type=83\n' $((PART_MIB * 2048)) | sfdisk -q "$I"
rm -f "$W/card.fs"; mke2fs -q -t ext4 -L c69-root -m 1 -E lazy_itable_init=0,lazy_journal_init=0,resize=4194304 -d "$R" "$W/card.fs" ${FS_MIB}M
# Only the first part of the partition is written; the first start grows it.
dd if="$W/card.fs" of="$I" bs=1M seek=1 conv=notrunc status=none
truncate -s $((FS_MIB + 1))M "$I"
pigz -9 -c "$I" > "$W/c69-card.img.gz"
rm -f "$W/card.fs"; ls -l "$W/c69-card.img.gz"
