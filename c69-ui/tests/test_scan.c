// SPDX-License-Identifier: GPL-2.0-only
/* Compares scan.c with upstream's hardware-verified encode_diff(), which the
 * Makefile extracts from scripts/eink_dashboard.c into upstream_encode.inc. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "upstream_encode.inc"

#undef V_SYNC
#undef V_UP
#include "panel.h"

int main(void)
{
	static uint8_t a[PANEL_PIXELS], b[PANEL_PIXELS];
	enum { STRIDE = 320 };
	static uint32_t want[STRIDE * SCAN_H], got[STRIDE * SCAN_H];
	struct dumb_buf buf = { .pitch = STRIDE * 4, .map = want };

	srand(1);
	for (int i = 0; i < PANEL_PIXELS; i++) {
		a[i] = rand() & 1;
		b[i] = rand() & 1;
	}
	encode_diff(&buf, a, b, 0);
	scan_encode_diff(got, STRIDE, a, b);
	if (memcmp(want, got, sizeof(got)))
		return puts("diff scan differs from upstream"), 1;
	for (int code = 1; code <= 2; code++) {
		encode_diff(&buf, a, b, code);
		scan_encode_solid(got, STRIDE, code);
		if (memcmp(want, got, sizeof(got)))
			return puts("solid scan differs from upstream"), 1;
	}
	puts("scan words match upstream");
	return 0;
}
