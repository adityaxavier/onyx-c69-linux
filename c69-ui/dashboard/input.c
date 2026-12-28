// SPDX-License-Identifier: GPL-2.0-only
/*
 * Buttons and touch from evdev. Devices are recognised by what they can do,
 * not by name or number, and touch is scaled by the range the driver reports,
 * so this does not depend on which touch controller a batch has.
 *
 *   page up / page down   previous / next; held: repeats
 *   centre                select; held: back
 *   power                 power menu
 *
 * Bluetooth keyboards and page turners work the same way: arrows or page keys
 * move, Enter opens, Escape goes back.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "input.h"

#define MAX_DEV 16
#define HOLD_MS 600
#define REPEAT_MS 450

struct dev {
	int fd;
	char node[32];
	int touch, x_code, y_code;
	int xmin, xmax, ymin, ymax;
	int x, y, down, dirty, slot;
	int dropped; /* SYN_DROPPED: ignore until the next report */
};

static struct dev devs[MAX_DEV];
static int ndev, W, H;
static struct input_handler on;
static int held_key, hold_fired;
static long long hold_due;

static long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int has(const unsigned long *bits, int n)
{
	int b = 8 * sizeof(long);

	return (bits[n / b] >> (n % b)) & 1;
}

static int plain(int k)
{
	switch (k) {
	case KEY_UP:
	case KEY_LEFT: return KEY_PAGEUP;
	case KEY_DOWN:
	case KEY_RIGHT:
	case KEY_SPACE: return KEY_PAGEDOWN;
	case KEY_KPENTER: return KEY_ENTER;
	default: return k;
	}
}

static int is_nav_key(int k)
{
	return k == KEY_PAGEUP || k == KEY_PAGEDOWN || k == KEY_BACK ||
	       k == KEY_HOMEPAGE || k == KEY_HOME || k == KEY_ENTER ||
	       k == KEY_POWER;
}

static int probe(struct dev *d)
{
	unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };
	unsigned long abs[ABS_MAX / (8 * sizeof(long)) + 1] = { 0 };
	struct input_absinfo ax, ay;

	ioctl(d->fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(d->fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
	if (has(abs, ABS_MT_POSITION_X) && has(abs, ABS_MT_POSITION_Y)) {
		d->x_code = ABS_MT_POSITION_X;
		d->y_code = ABS_MT_POSITION_Y;
	} else if (has(abs, ABS_X) && has(abs, ABS_Y) && has(keys, BTN_TOUCH)) {
		d->x_code = ABS_X;
		d->y_code = ABS_Y;
	} else {
		for (int k = 0; k < KEY_MAX; k++)
			if (has(keys, k) && is_nav_key(k))
				return 1;
		return 0;
	}
	if (ioctl(d->fd, EVIOCGABS(d->x_code), &ax) < 0 ||
	    ioctl(d->fd, EVIOCGABS(d->y_code), &ay) < 0 ||
	    ax.maximum <= ax.minimum || ay.maximum <= ay.minimum)
		return 0;
	d->touch = 1;
	d->xmin = ax.minimum;
	d->xmax = ax.maximum;
	d->ymin = ay.minimum;
	d->ymax = ay.maximum;
	return 1;
}

static void add(const char *path, const char *node, int fake)
{
	struct dev d = { .fd = -1 };

	for (int i = 0; i < ndev; i++)
		if (!strcmp(devs[i].node, node))
			return;
	if (ndev == MAX_DEV)
		return;
	d.fd = open(path, (fake ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC);
	if (d.fd < 0)
		return;
	snprintf(d.node, sizeof(d.node), "%.31s", node);
	if (fake) {
		/* A pipe of struct input_event, for tests. Same axis range as
		 * the stock Android touch driver. */
		d.touch = 1;
		d.x_code = ABS_MT_POSITION_X;
		d.y_code = ABS_MT_POSITION_Y;
		d.xmax = 1072;
		d.ymax = 1448;
	} else if (!probe(&d)) {
		close(d.fd);
		return;
	}
	devs[ndev++] = d;
}

void input_rescan(void)
{
	const char *fifo = getenv("C69_INPUT_FIFO");
	DIR *dir;
	struct dirent *e;

	if (fifo) {
		add(fifo, "fifo", 1);
		return;
	}
	dir = opendir("/dev/input");
	if (!dir)
		return;
	while ((e = readdir(dir))) {
		char path[300];

		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
		add(path, e->d_name, 0);
	}
	closedir(dir);
}

void input_init(const struct input_handler *h, int panel_w, int panel_h)
{
	on = *h;
	W = panel_w;
	H = panel_h;
	input_rescan();
}

int input_pollfds(struct pollfd *p, int max)
{
	int n = 0;

	for (int i = 0; i < ndev && n < max; i++)
		p[n++] = (struct pollfd){ .fd = devs[i].fd, .events = POLLIN };
	return n;
}

int input_timeout(void)
{
	long long left;

	if (!held_key)
		return -1;
	left = hold_due - now_ms();
	return left > 0 ? (int)left : 0;
}

static int is_centre(int k)
{
	return k != KEY_PAGEUP && k != KEY_PAGEDOWN && k != KEY_POWER;
}

static void key(int code, int value)
{
	if (code == KEY_ESC && value == 1)
		on.action(ACT_BACK);
	code = plain(code);
	if (!is_nav_key(code) || value == 2) /* we do our own repeat */
		return;
	if (value) {
		held_key = code;
		hold_fired = 0;
		hold_due = now_ms() + HOLD_MS;
		return;
	}
	if (code != held_key)
		return; /* pressed while another app was in front */
	held_key = 0;
	if (hold_fired)
		return;
	on.action(code == KEY_PAGEUP     ? ACT_PREV
		  : code == KEY_PAGEDOWN ? ACT_NEXT
		  : code == KEY_POWER    ? ACT_POWER
					 : ACT_SELECT);
}

static void check_hold(void)
{
	if (!held_key || now_ms() < hold_due)
		return;
	if (is_centre(held_key)) {
		if (!hold_fired)
			on.action(ACT_BACK);
		hold_due = now_ms() + 3600000;
	} else if (held_key == KEY_POWER) {
		/* Holding it is the hardware reset; stay out of the way. */
		hold_due = now_ms() + 3600000;
	} else {
		on.action(held_key == KEY_PAGEUP ? ACT_PREV_HELD
						 : ACT_NEXT_HELD);
		hold_due = now_ms() + REPEAT_MS;
	}
	hold_fired = 1;
}

static int scale(int v, int min, int max, int size)
{
	long r = (long)(v - min) * size / (max - min + 1);

	return r < 0 ? 0 : r >= size ? size - 1 : (int)r;
}

static void event(struct dev *d, const struct input_event *e)
{
	if (e->type == EV_SYN && e->code == SYN_DROPPED) {
		d->dropped = 1;
		held_key = 0;
		if (d->touch && d->down) {
			d->down = 0;
			d->dirty = 1;
		}
		return;
	}
	if (d->dropped && !(e->type == EV_SYN && e->code == SYN_REPORT))
		return;
	if (e->type == EV_KEY && e->code == BTN_TOUCH && d->x_code == ABS_X) {
		d->down = e->value;
		d->dirty = 1;
	} else if (e->type == EV_KEY) {
		key(e->code, e->value);
	} else if (e->type == EV_ABS && d->touch) {
		if (e->code == ABS_MT_SLOT)
			d->slot = e->value;
		if (d->slot) /* first finger only */
			return;
		if (e->code == d->x_code)
			d->x = e->value;
		else if (e->code == d->y_code)
			d->y = e->value;
		else if (e->code == ABS_MT_TRACKING_ID)
			d->down = e->value >= 0;
		else
			return;
		d->dirty = 1;
	} else if (e->type == EV_SYN && e->code == SYN_REPORT) {
		d->dropped = 0;
		if (d->dirty)
			on.touch(scale(d->x, d->xmin, d->xmax, W),
				 scale(d->y, d->ymin, d->ymax, H), d->down);
		d->dirty = 0;
	}
}

void input_process(void)
{
	for (int i = 0; i < ndev; i++) {
		struct input_event e;
		ssize_t n;

		while ((n = read(devs[i].fd, &e, sizeof(e))) == sizeof(e))
			event(&devs[i], &e);
		if (n < 0 && errno == ENODEV) {
			close(devs[i].fd);
			devs[i--] = devs[--ndev];
		}
	}
	check_hold();
}

void input_discard(void)
{
	struct input_event e;

	for (int i = 0; i < ndev; i++) {
		while (read(devs[i].fd, &e, sizeof(e)) == sizeof(e))
			;
		if (devs[i].down)
			on.touch(0, 0, 0);
		devs[i].down = devs[i].dirty = 0;
	}
	held_key = 0;
}
