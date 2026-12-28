#!/bin/sh
# Regenerates the 1-bit fonts. Needs node; run from an empty directory:
#   npm i lv_font_conv@1.5.3 @fontsource/inter@5 @fortawesome/fontawesome-free@5
#   sh /path/to/generate.sh /path/to/c69-ui/dashboard/fonts
# Inter and Font Awesome Free are both under the SIL Open Font License 1.1.
set -e
out=$1
inter=node_modules/@fontsource/inter/files/inter
icons=node_modules/@fortawesome/fontawesome-free/webfonts/fa-solid-900.woff
brands=node_modules/@fortawesome/fontawesome-free/webfonts/fa-brands-400.woff
# wifi microchip battery(5) plug book cog power chevrons sd hdd lock check
# redo clock info keyboard keys; folder file(2) image globe keyboard headphones
# gamepad mouse phone desktop trash copy cut paste plus pen eye bars
fa=0xf1eb,0xf2db,0xf240-0xf244,0xf1e6,0xf02d,0xf013,0xf011,0xf054,0xf053
fa=$fa,0xf7c2,0xf0a0,0xf023,0xf00c,0xf01e,0xf017,0xf05a,0xf55a,0xf078,0xf077
fa=$fa,0xf12d,0xf0e7,0xf2c9,0xf00d,0xf072,0xf042,0xf0c1
fa=$fa,0xf07b,0xf15b,0xf15c,0xf03e,0xf0ac,0xf11c,0xf025,0xf11b,0xf8cc,0xf3cd
fa=$fa,0xf108,0xf1f8,0xf0c5,0xf0c4,0xf0ea,0xf067,0xf304,0xf06e,0xf0c9

text() { # name size weight
	npx lv_font_conv --bpp 1 --size "$2" --format lvgl --no-compress \
		--lv-include lvgl.h --lv-font-name "$1" -o "$out/$1.c" \
		--font "$inter-latin-$3-normal.woff" \
		-r 0x20-0x7e,0xa0-0xff,0x2013,0x2014,0x2018,0x2019,0x201c,0x201d,0x2026,0x2022 \
		--font "$inter-latin-ext-$3-normal.woff" -r 0x100-0x17f \
		--font "$icons" -r "$fa" --font "$brands" -r 0xf293
}
text font_small 23 500
text font_value 27 500
text font_body 31 600
text font_title 42 700
