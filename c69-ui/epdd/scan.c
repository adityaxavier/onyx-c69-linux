// SPDX-License-Identifier: GPL-2.0-only
/*
 * Raw timing words for the MXO4300 FPGA and ED060XH7 panel.
 *
 * The bit layout, line timing and pixel order come from encode_diff() in
 * scripts/eink_dashboard.c of https://github.com/AkzXrated/onyx-c69-linux
 * (GPL-2.0), where they were verified on hardware.
 * tests/test_scan.c checks this file against that function word for word.
 */
#include <string.h>

#include "panel.h"

#define GDCLK_LOW 37
#define V_SYNC 2
#define V_UP 5
#define DATA_X 37
#define DATA_WORDS (PANEL_H / 4)
#define FIRST_LINE (V_SYNC + V_UP)

#define BIT_GDCLK 0x00020000U
#define BIT_GDSP 0x00040000U
#define BIT_SDSP 0x00080000U
#define BIT_SDOE 0x00100000U
#define BIT_GDOE 0x00200000U
#define BIT_SDLE 0x00400000U
#define OPAQUE 0xFF000000U

static uint32_t control_word(int x, int y)
{
	int lin = y * SCAN_W + x;
	int gdsp_start = 169 + V_SYNC * SCAN_W;
	int in_oe = y >= V_SYNC && y < FIRST_LINE + PANEL_W;
	int in_data = y >= FIRST_LINE && y < FIRST_LINE + PANEL_W;
	uint32_t v = OPAQUE;

	if (y < FIRST_LINE + PANEL_W && x >= GDCLK_LOW)
		v |= BIT_GDCLK;
	if (lin < gdsp_start || lin >= gdsp_start + V_SYNC * SCAN_W)
		v |= BIT_GDSP;
	if (in_oe)
		v |= BIT_GDOE | BIT_SDOE;
	if (in_data && x >= 9 && x < 20)
		v |= BIT_SDLE;
	if (!(in_data && x >= DATA_X && x < DATA_X + DATA_WORDS))
		v |= BIT_SDSP;
	return v;
}

static const uint32_t *control_scan(void)
{
	static uint32_t ctl[SCAN_W * SCAN_H];
	static int ready;

	if (!ready) {
		for (int y = 0; y < SCAN_H; y++)
			for (int x = 0; x < SCAN_W; x++)
				ctl[y * SCAN_W + x] = control_word(x, y);
		ready = 1;
	}
	return ctl;
}

static void encode(uint32_t *out, int stride, const uint8_t *from,
		   const uint8_t *to, int solid)
{
	const uint32_t *ctl = control_scan();
	uint32_t row[SCAN_W];

	for (int y = 0; y < SCAN_H; y++) {
		memcpy(row, ctl + y * SCAN_W, sizeof(row));
		if (y >= FIRST_LINE && y < FIRST_LINE + PANEL_W) {
			/* Scan lines run right to left across the portrait. */
			int sx = PANEL_W - 1 - (y - FIRST_LINE);

			for (int i = 0; i < DATA_WORDS; i++) {
				uint32_t byte = 0;

				for (int k = 0; k < 4; k++) {
					int p = (i * 4 + k) * PANEL_W + sx;
					uint32_t code = solid;

					if (from && from[p] != to[p])
						code = to[p] ? DRIVE_BLACK
							     : DRIVE_WHITE;
					byte |= code << (6 - 2 * k);
				}
				row[DATA_X + i] |= byte;
			}
		}
		memcpy(out + y * stride, row, sizeof(row));
	}
}

void scan_encode_diff(uint32_t *out, int stride, const uint8_t *from,
		      const uint8_t *to)
{
	encode(out, stride, from, to, DRIVE_HOLD);
}

void scan_encode_solid(uint32_t *out, int stride, int code)
{
	encode(out, stride, NULL, NULL, code);
}
