#!/bin/bash
# Builds the memory-only C69HD test image from source.
#   bash build.sh WORKDIR
# Needs: gcc-aarch64-linux-gnu flex bison bc libssl-dev libelf-dev mkbootimg git curl dpkg
# Output: WORKDIR/c69-test.img, for `fastboot boot` only.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?usage: build.sh WORKDIR}"; W=$(cd "$1" && pwd); cd "$W"
KVER=6.19.14
PORT_COMMIT=0834f1f186314c9fe58f29fe4d17e79b5d7764c1
STOCK_DTB_SHA=65d497a7d4ddcb87b263e4239805213d11f3d1905bbced72f551b9e827b9bc7f
BUSYBOX=busybox-static_1.36.1-6ubuntu3.1_arm64.deb
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-

[ -d port ] || git clone -q https://github.com/AkzXrated/onyx-c69-linux port
git -C port checkout -q "$PORT_COMMIT"
[ -d vendor ] || git clone -q --depth 1 https://github.com/Zeusx212/android_device_onyx_c69 vendor
echo "$STOCK_DTB_SHA  vendor/prebuilt/dtb.img" | sha256sum -c --quiet
if [ ! -f busybox/ok ]; then
    mkdir -p busybox
    curl -fsSL -o busybox/bb.deb "http://ports.ubuntu.com/pool/main/b/busybox/$BUSYBOX"
    dpkg-deb -x busybox/bb.deb busybox/root
    find busybox/root -type f -name busybox -exec cp {} busybox/busybox \;
    touch busybox/ok
fi

K=$W/linux-$KVER
if [ ! -f "$K/.c69-patched" ]; then
    [ -d "$K" ] || curl -fsSL "https://codeload.github.com/gregkh/linux/tar.gz/refs/tags/v$KVER" | tar xz
    cd "$K"
    for p in dsi-host-c69 dsi-phy-14nm-c69 misc-kconfig-makefile panel-kconfig-makefile power-supply-kconfig-makefile; do
        git apply "$W/port/patches/$p.patch"
    done
    touch .c69-patched
fi
cd "$K"
cp "$W/port/patches/onyx-c69-tps6518x.c" drivers/misc/
cp "$W/port/patches/panel-onyx-c69-stub.c" drivers/gpu/drm/panel/
cp "$W/port/patches/onyx-c69-smblite-chg.c" drivers/power/supply/
# Optional changes on top of the port's drivers, given as patch files.
for p in ${KERNEL_PATCHES:-}; do patch -s -p1 < "$p"; done
# Never look for an installed system on the reader's storage.
sed 's/ root=PARTLABEL=userdata//' "$W/port/dts/qcs2290-onyx-c69.dts" > arch/arm64/boot/dts/qcom/qcs2290-onyx-c69.dts
[ -z "${DTS_APPEND:-}" ] || cat $DTS_APPEND >> arch/arm64/boot/dts/qcom/qcs2290-onyx-c69.dts
if grep -q "root=" arch/arm64/boot/dts/qcom/qcs2290-onyx-c69.dts; then echo "root= still set"; exit 1; fi

cat > "$W/initramfs.list" <<L
dir /bin 0755 0 0
dir /etc 0755 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
file /bin/busybox $W/busybox/busybox 0755 0 0
file /init $HERE/init 0755 0 0
file /etc/udhcpd.conf $HERE/udhcpd.conf 0644 0 0
L
[ -f .config ] || make -s defconfig
F=$W/port/scripts
scripts/kconfig/merge_config.sh -m .config "$F"/c69_{lean,mainline,wifi,drm}.fragment >/dev/null 2>&1
# With TRIM_MODULES, only modules that CONFIG_FRAGMENT asks for are built.
[ -z "${TRIM_MODULES:-}" ] || sed -i 's/^\(CONFIG_[A-Z0-9_]*\)=m$/# \1 is not set/' .config
[ -z "${CONFIG_FRAGMENT:-}" ] || scripts/kconfig/merge_config.sh -m .config $CONFIG_FRAGMENT >/dev/null 2>&1
scripts/config --set-str INITRAMFS_SOURCE "${INITRAMFS:-$W/initramfs.list}" --set-val INITRAMFS_ROOT_UID "$(id -u)" --set-val INITRAMFS_ROOT_GID "$(id -g)"
# xz keeps the kernel plus this system inside the memory the shim announces.
scripts/config -d INITRAMFS_COMPRESSION_GZIP -e INITRAMFS_COMPRESSION_XZ
make -s olddefconfig
make -j"$(nproc)" Image ${TRIM_MODULES:+modules} qcom/qcs2290-onyx-c69.dtb > "$W/kernel-build.log" 2>&1

bash "$HERE/pack.sh" "$K/arch/arm64/boot/Image" "$K/arch/arm64/boot/dts/qcom/qcs2290-onyx-c69.dtb" \
    "$W/port/scripts/dtb_shim.S" "$W/vendor/prebuilt/dtb.img" "${OUT:-$W/c69-test.img}"
