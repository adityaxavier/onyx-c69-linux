#!/bin/sh
# Regenerates the 1-bit icon font. Needs node; run from an empty directory:
#   npm i lv_font_conv@1.5.3 @fortawesome/fontawesome-free@5
#   sh /path/to/generate.sh /path/to/c69-browser/src/fonts
# Font Awesome Free is under the SIL Open Font License 1.1.
npx lv_font_conv --bpp 1 --size 34 --format lvgl --no-compress \
	--lv-include lvgl.h --lv-font-name font_web -o "$1/font_web.c" \
	--font node_modules/@fortawesome/fontawesome-free/webfonts/fa-solid-900.woff \
	-r 0xf0ac,0xf02e,0xf060,0xf061,0xf0c9,0xf002,0xf019,0xf021,0xf031,0xf2f5 \
	-r 0xf0c1,0xf015,0xf12d,0xf00c,0xf00d
