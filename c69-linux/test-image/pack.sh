#!/bin/bash
# Packs a mainline kernel for the C69HD's bootloader.
#   bash pack.sh IMAGE MAINLINE_DTB DTB_SHIM_S STOCK_DTB OUT.img
# The bootloader insists on the stock device tree, so the shim in front of the
# kernel swaps in the mainline one after the bootloader hands over.
set -euo pipefail
[ $# = 5 ] || { sed -n 2,3p "$0"; exit 1; }
IMAGE=$(realpath "$1") DTB=$(realpath "$2") SHIM=$(realpath "$3") STOCK=$(realpath "$4") OUT=$(realpath -m "$5")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
C=${CROSS_COMPILE:-aarch64-linux-gnu-}

# The mainline tree must fit in the gap before the kernel, and kernel + 2 MiB
# must fit in the memory size the shim announces.
[ "$(stat -c %s "$DTB")" -le $((0x1ff000)) ] || { echo "device tree too big"; exit 1; }
need=$(( $(od -An -t u8 -j 16 -N 8 "$IMAGE") + 0x200000 ))
have=$(( $(sed -n 's/^ *\.quad *\(0x[0-9a-f]*\) *\/\* 0x10: image_size.*/\1/p' "$SHIM") ))
[ "$need" -le "$have" ] || { echo "kernel needs $need bytes, shim announces $have"; exit 1; }

sed "s|DTB_PATH|$DTB|;s|IMAGE_PATH|$IMAGE|" "$SHIM" > "$T/shim.S"
"${C}gcc" -c "$T/shim.S" -o "$T/shim.o"
"${C}ld" -Ttext=0 -o "$T/shim.elf" "$T/shim.o"
"${C}objcopy" -O binary "$T/shim.elf" "$T/shim.bin"
gzip -9n < "$T/shim.bin" > "$T/shim.gz"
: > "$T/empty"
# Ubuntu's mkbootimg package lacks a signing module that is not used here.
if ! mkbootimg --help >/dev/null 2>&1; then
    mkdir -p "$T/py/gki"; : > "$T/py/gki/__init__.py"
    echo 'generate_gki_certificate = None' > "$T/py/gki/generate_gki_certificate.py"
    export PYTHONPATH="$T/py"
fi
mkbootimg --header_version 2 --board c69-linux --pagesize 4096 --base 0 --kernel_offset 0x8000 \
    --ramdisk_offset 0x01000000 --tags_offset 0x100 --dtb_offset 0x01f00000 \
    --kernel "$T/shim.gz" --ramdisk "$T/empty" --dtb "$STOCK" --output "$OUT"
[ -z "${KEEP_SHIM:-}" ] || cp "$T/shim.bin" "$KEEP_SHIM"
echo "$OUT: $(stat -c %s "$OUT") bytes, kernel memory $((need >> 20)) of $((have >> 20)) MiB"
