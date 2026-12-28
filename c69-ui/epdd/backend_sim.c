// SPDX-License-Identifier: GPL-2.0-only
/*
 * Simulated panel. Decodes the same scan words the real one receives, models
 * each pixel as needing MIN_FRAMES of drive to change, and writes what the
 * glass would show to $C69_EPD_SIM_OUT (PGM) after every drive.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "panel.h"

#define MIN_FRAMES 10
#define FRAME_US 11627 /* 86 Hz */

static uint32_t scan[SCAN_W * SCAN_H];
static uint8_t glass[PANEL_PIXELS]; /* 1 = black */
static int awake, realtime, drives;

static void sim_save(void)
{
	const char *out = getenv("C69_EPD_SIM_OUT");
	char tmp[512];
	FILE *f;

	if (!out)
		return;
	snprintf(tmp, sizeof(tmp), "%s.tmp", out);
	f = fopen(tmp, "wb");
	if (!f)
		return;
	fprintf(f, "P5\n%d %d\n255\n", PANEL_W, PANEL_H);
	for (int i = 0; i < PANEL_PIXELS; i++)
		fputc(glass[i] ? 0 : 255, f);
	fclose(f);
	rename(tmp, out);
}

static int sim_init(void)
{
	realtime = getenv("C69_EPD_SIM_FAST") == NULL;
	/* Start with rubbish on the glass, as after a boot logo. */
	for (int i = 0; i < PANEL_PIXELS; i++)
		glass[i] = (i / PANEL_W / 64 + i % PANEL_W / 64) & 1;
	return 0;
}

static int sim_wake(void)
{
	if (realtime)
		usleep(350000);
	memset(scan, 0, sizeof(scan));
	awake = 1;
	return 0;
}

static uint32_t *sim_scan(int *stride)
{
	*stride = SCAN_W;
	return scan;
}

static int sim_drive(int frames)
{
	const char *f = getenv("C69_EPD_SIM_FAIL_AT");

	drives++;
	if (f && atoi(f) == drives)
		return -EIO;
	if (!awake)
		return -EINVAL;
	for (int sy = 0; sy < PANEL_H && frames >= MIN_FRAMES; sy++) {
		for (int sx = 0; sx < PANEL_W; sx++) {
			uint32_t w = scan[(7 + 757 - sx) * SCAN_W + 37 + sy / 4];
			int code = (w >> (6 - 2 * (sy % 4))) & 3;

			if (code == DRIVE_BLACK)
				glass[sy * PANEL_W + sx] = 1;
			else if (code == DRIVE_WHITE)
				glass[sy * PANEL_W + sx] = 0;
		}
	}
	if (realtime)
		usleep(60000 + (frames + 2) * FRAME_US);
	sim_save();
	return 0;
}

static void sim_sleep(void)
{
	awake = 0;
}

const struct backend backend_sim = { "sim", sim_init, sim_wake, sim_scan,
				     sim_drive, sim_sleep };
