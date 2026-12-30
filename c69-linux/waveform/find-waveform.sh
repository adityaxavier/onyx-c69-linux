#!/bin/sh
# Looks for the e-ink waveform in the reader's stock Android. Only reads.
# Run it on the reader under Linux; it prints a report and leaves copies in
# /tmp/waveform.
#   adb shell sh < find-waveform.sh      or      ssh ... sh < find-waveform.sh
O=/tmp/waveform; M=/tmp/wf-mount; mkdir -p $O $M
part() {
    for u in /sys/block/mmcblk0/mmcblk0p*/uevent; do
        grep -qx "PARTNAME=$1" "$u" 2>/dev/null || continue
        u=${u%/uevent}; echo "/dev/${u##*/}"; return
    done
}
u32() { od -An -t u4 -j "$2" -N 4 "$1" | tr -d ' \n'; }
name() { # FILE: the waveform's own name, stored inside it
    o=$(($(u32 "$1" 28) & 0xffffff)); [ $o -gt 0 ] && [ $o -lt 65536 ] || return
    n=$(od -An -t u1 -j $o -N 1 "$1" | tr -d ' \n'); dd if="$1" bs=1 skip=$((o + 1)) count="$n" 2>/dev/null | tr -cd ' -~'
}
show() { echo "    $(stat -c %s "$1") bytes, sha256 $(sha256sum < "$1" | cut -c1-16), size field $(u32 "$1" 4), name $(name "$1")"; }

look() { # LABEL, with a file system on $M
    find $M -xdev \( -iname '*.wbf' -o -iname '*.wrf' -o -ipath '*waveform*' -o -iname '*cfa_lut*' \) 2>/dev/null | head -40 | while read -r f; do
        echo "  $1: ${f#$M}"
        [ -f "$f" ] || continue
        case $f in *.wbf|*.WBF|*.bin|*.wrf) c="$O/$1$(echo "${f#$M}" | tr / _)"; cp "$f" "$c" && show "$c" ;; esac
    done
}
try() { # LABEL DEVICE [OFFSET SIZE]
    d=$2
    if [ -n "$3" ]; then d=$(losetup -f); losetup -r -o "$3" "$d" "$2" || { echo "  $1: cannot be opened"; return; }; fi
    if mount -t ext4 -o ro,noload "$d" $M 2>/dev/null || mount -t erofs -o ro "$d" $M 2>/dev/null; then
        echo "$1: read"; look "$1"; umount $M
    else
        echo "$1: not a file system this kernel can read (type bytes $(od -An -t x1 -j 1080 -N 2 "$d"; od -An -t x1 -j 1024 -N 4 "$d"))"
    fi
    [ -z "$3" ] || losetup -d "$d"
}

echo "== Built-in storage"
P=$(part onyxconfig); [ -n "$P" ] && try onyxconfig "$P"

S=$(part super)
if [ -n "$S" ] && [ "$(u32 "$S" 12288)" = 1095520304 ]; then
    T=$((12288 + $(u32 "$S" 12296)))
    np=$(u32 "$S" 12372); ps=$(u32 "$S" 12376); eo=$(u32 "$S" 12380); es=$(u32 "$S" 12388)
    i=0
    while [ $i -lt "$np" ]; do
        p=$((T + $(u32 "$S" 12368) + i * ps)); i=$((i + 1))
        l=$(dd if="$S" bs=1 skip=$p count=36 2>/dev/null | tr -d '\0'); x=$(u32 "$S" $((p + 40))); k=$(u32 "$S" $((p + 44)))
        [ "$k" -gt 0 ] || continue
        e=$((T + eo + x * es)); start=$(u32 "$S" $((e + 12)))
        [ "$k" = 1 ] || echo "  ($l is in $k pieces, only the first is looked at)"
        try "$l" "$S" $((start * 512))
    done
else
    echo "super: not in the expected format"
fi

echo "== Android's kernel"
B=$(part boot_a)
if [ -n "$B" ] && [ "$(dd if="$B" bs=8 count=1 2>/dev/null)" = 'ANDROID!' ]; then
    n=$(u32 "$B" 8); pg=$(u32 "$B" 36)
    dd if="$B" bs="$pg" skip=1 count=$((n / pg + 1)) 2>/dev/null | gunzip -c > /tmp/k 2>/dev/null
    echo "kernel: $(strings -n 20 /tmp/k | grep -m 1 '^Linux version')"
    # A waveform's name sits a little after its header; its size is in byte 4.
    strings -t d -n 12 /tmp/k | grep -E '^ *[0-9]+ +[0-9]{3}_R[0-9]{3}_[A-Z0-9_]+$' | while read -r at nm; do
        h=$((at - 65)); s=$(u32 /tmp/k $((h + 4)))
        echo "  found $nm at $h"
        [ "$s" -gt 1000 ] && [ "$s" -lt 2000000 ] || continue
        tail -c +$((h + 1)) /tmp/k | head -c "$s" > "$O/kernel_$nm.wbf"; show "$O/kernel_$nm.wbf"
    done
    rm -f /tmp/k
fi
rmdir $M; echo "== Copies"; ls -l $O
