/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef INPUT_H
#define INPUT_H
#include <poll.h>

enum action { ACT_PREV, ACT_NEXT, ACT_SELECT, ACT_BACK, ACT_POWER,
	      ACT_PREV_HELD, ACT_NEXT_HELD };

struct input_handler {
	void (*action)(enum action a);
	void (*touch)(int x, int y, int down); /* panel pixels */
};

void input_init(const struct input_handler *h, int panel_w, int panel_h);
/* Looks for devices that appeared since, such as a touch driver. */
void input_rescan(void);
int input_pollfds(struct pollfd *p, int max);
/* Milliseconds until a held key needs input_process(), or -1. */
int input_timeout(void);
void input_process(void);
/* Drops everything queued: used when coming back from another app. */
void input_discard(void);
#endif
