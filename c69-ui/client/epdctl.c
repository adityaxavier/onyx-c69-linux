// SPDX-License-Identifier: GPL-2.0-only
/* c69-epdctl: first-light tests for the panel, without the dashboard. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c69_epd.h"

static int usage(void)
{
	fprintf(stderr, "usage: c69-epdctl clear | pattern | show FILE.pgm\n"
			"The picture stays until another app draws.\n");
	return 2;
}

static int load_pgm(const char *path, uint8_t *fb, int w, int h, int stride)
{
	FILE *f = fopen(path, "rb");
	int iw, ih, max, c;

	if (!f || fscanf(f, "P5 %d %d %d", &iw, &ih, &max) != 3 || max != 255 ||
	    iw <= 0 || ih <= 0) {
		fprintf(stderr, "%s: not an 8-bit binary PGM\n", path);
		if (f)
			fclose(f);
		return -1;
	}
	fgetc(f);
	for (int y = 0; y < ih; y++)
		for (int x = 0; x < iw && (c = fgetc(f)) != EOF; x++)
			if (x < w && y < h)
				fb[y * stride + x] = c;
	fclose(f);
	return 0;
}

int main(int argc, char **argv)
{
	struct c69_epd *e;
	uint8_t *fb;
	int w, h, s, ret;

	if (argc < 2)
		return usage();
	e = c69_epd_open(NULL);
	if (!e) {
		perror("c69-epdctl: cannot reach c69-epdd");
		return 1;
	}
	fb = c69_epd_fb(e);
	w = c69_epd_width(e);
	h = c69_epd_height(e);
	s = c69_epd_stride(e);
	if (!strcmp(argv[1], "pattern")) {
		/* A frame, an L in the top left, and grey steps. If any of it
		 * is mirrored, cut off or shifted, the geometry is wrong. */
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int edge = x < 4 || y < 4 || x >= w - 4 ||
					   y >= h - 4;
				int ell = (x >= 60 && x < 90 && y >= 60 &&
					   y < 260) ||
					  (x >= 60 && x < 180 && y >= 230 &&
					   y < 260);
				int step = y >= 600 && y < 800 && x >= 60 &&
					   x < w - 60;

				fb[y * s + x] = edge || ell ? 0
						: step ? (x - 60) * 16 /
								 (w - 120) * 17
						       : 255;
			}
	} else if (!strcmp(argv[1], "show") && argc == 3) {
		if (load_pgm(argv[2], fb, w, h, s))
			return 1;
	} else if (strcmp(argv[1], "clear")) {
		return usage();
	}
	ret = c69_epd_wait(e, c69_epd_update(e, 0, 0, w, h, C69_MODE_FULL, 0),
			   10000);
	if (ret)
		fprintf(stderr, "c69-epdctl: %s\n", strerror(-ret));
	c69_epd_close(e);
	return ret != 0;
}
