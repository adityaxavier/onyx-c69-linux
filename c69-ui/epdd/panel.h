/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef EPDD_PANEL_H
#define EPDD_PANEL_H
#include <stdint.h>

#define PANEL_W 758
#define PANEL_H 1024
#define PANEL_PIXELS (PANEL_W * PANEL_H)

/* One scan of the panel is a 301x769 picture of raw timing words. */
#define SCAN_W 301
#define SCAN_H 769

enum { DRIVE_HOLD = 0, DRIVE_BLACK = 1, DRIVE_WHITE = 2 };

/* Fills `out` (stride in 32-bit words) with the scan that moves each pixel
 * from `from` to `to` (1 = black), leaving equal pixels alone. */
void scan_encode_diff(uint32_t *out, int stride, const uint8_t *from,
		      const uint8_t *to);
/* Same, but every pixel gets the same drive code. */
void scan_encode_solid(uint32_t *out, int stride, int code);

struct backend {
	const char *name;
	int (*init)(void);
	/* Power the FPGA and link up; the scan buffer is valid until sleep. */
	int (*wake)(void);
	uint32_t *(*scan)(int *stride);
	/* High voltage on, show the scan for n frames, idle, voltage off. */
	int (*drive)(int frames);
	void (*sleep)(void);
};

extern const struct backend backend_drm;
extern const struct backend backend_sim;
#endif
