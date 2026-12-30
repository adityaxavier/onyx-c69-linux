// SPDX-License-Identifier: GPL-2.0-only
/* c69-dashboard: main loop. Sleeps in poll() unless something happened. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bt.h"
#include "c69_epd.h"
#include "input.h"
#include "lvgl.h"
#include "sys.h"
#include "ui.h"

static struct c69_epd *epd;
static lv_area_t box;
static int box_used, last_marker, screens, full_next = 1;
static pid_t app;
static enum app app_kind;
static int sigpipe[2];
static lv_indev_t *keys, *touch;
static uint32_t key_code;
static int key_down, touch_x, touch_y, touch_down;

static uint32_t tick(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
	(void)px; /* LVGL draws straight into the shared framebuffer */
	if (box_used) {
		box.x1 = LV_MIN(box.x1, a->x1);
		box.y1 = LV_MIN(box.y1, a->y1);
		box.x2 = LV_MAX(box.x2, a->x2);
		box.y2 = LV_MAX(box.y2, a->y2);
	} else {
		box = *a;
	}
	box_used = 1;
	if (lv_display_flush_is_last(d)) {
		last_marker = c69_epd_update(
			epd, box.x1, box.y1, lv_area_get_width(&box),
			lv_area_get_height(&box),
			full_next ? C69_MODE_FULL : C69_MODE_FAST,
			C69_FLAG_NO_DITHER);
		full_next = 0;
		box_used = 0;
	}
	lv_display_flush_ready(d);
}

void app_new_screen(void)
{
	/* Partial updates leave faint traces; flash them away now and then. */
	if (config.full_every && ++screens >= config.full_every)
		app_clean_screen();
}

void app_clean_screen(void)
{
	screens = 0;
	full_next = 1;
	lv_obj_invalidate(lv_screen_active());
}

void app_finish_drawing(void)
{
	lv_refr_now(NULL);
	c69_epd_wait(epd, last_marker, 10000);
}

int app_start(enum app a, const char *path)
{
	const char *program = a == APP_BROWSER ? config.browser
					       : config.reader;
	sigset_t none;

	if (app || access(program, X_OK))
		return -1;
	app_kind = a;
	app = fork();
	if (app == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		execl(program, program, path, (char *)NULL);
		_exit(127);
	}
	if (app < 0) {
		app = 0;
		return -1;
	}
	return 0;
}

static void key_read(lv_indev_t *i, lv_indev_data_t *data)
{
	(void)i;
	data->key = key_code;
	data->state = key_down ? LV_INDEV_STATE_PRESSED
			       : LV_INDEV_STATE_RELEASED;
}

void app_send_key(uint32_t k)
{
	key_code = k;
	key_down = 1;
	lv_indev_read(keys);
	key_down = 0;
	lv_indev_read(keys);
}

static void touch_read(lv_indev_t *i, lv_indev_data_t *data)
{
	(void)i;
	data->point.x = touch_x;
	data->point.y = touch_y;
	data->state = touch_down ? LV_INDEV_STATE_PRESSED
				 : LV_INDEV_STATE_RELEASED;
}

static int usable(void)
{
	return c69_epd_has_focus(epd);
}

static void on_action(enum action a)
{
	if (usable())
		ui_action(a);
}

static void on_touch(int x, int y, int down)
{
	if (!usable())
		return;
	if (down) {
		touch_x = x;
		touch_y = y;
	}
	touch_down = down;
	lv_indev_read(touch);
}

static void on_child(int s)
{
	int e = errno;

	(void)s;
	if (write(sigpipe[1], "c", 1) < 0) {
		/* full: a wake-up is already pending */
	}
	errno = e;
}

static void reap_app(void)
{
	char c[16];
	int st;

	while (read(sigpipe[0], c, sizeof(c)) > 0)
		;
	/* Only ours: sys_run() and popen() wait for their own. */
	if (app && waitpid(app, &st, WNOHANG) == app) {
		app = 0;
		ui_app_closed(app_kind, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
	}
}

int main(void)
{
	const struct input_handler h = { on_action, on_touch };
	struct sigaction sa = { .sa_handler = on_child,
				.sa_flags = SA_RESTART | SA_NOCLDSTOP };
	int had_focus = 0;
	lv_display_t *d;

	for (int i = 0; !epd; i++) {
		epd = c69_epd_open(NULL);
		if (!epd && i == 20) {
			perror("c69-dashboard: cannot reach c69-epdd");
			return 1;
		}
		if (!epd)
			usleep(250000);
	}
	if (pipe2(sigpipe, O_CLOEXEC | O_NONBLOCK))
		return 1;
	sigaction(SIGCHLD, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	config_load();

	lv_init();
	lv_tick_set_cb(tick);
	d = lv_display_create(c69_epd_width(epd), c69_epd_height(epd));
	lv_display_set_color_format(d, LV_COLOR_FORMAT_L8);
	lv_display_set_buffers_with_stride(
		d, c69_epd_fb(epd), NULL,
		c69_epd_stride(epd) * c69_epd_height(epd), c69_epd_stride(epd),
		LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(d, flush);

	keys = lv_indev_create();
	lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
	lv_indev_set_mode(keys, LV_INDEV_MODE_EVENT);
	lv_indev_set_read_cb(keys, key_read);
	touch = lv_indev_create();
	lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
	lv_indev_set_mode(touch, LV_INDEV_MODE_EVENT);
	lv_indev_set_read_cb(touch, touch_read);

	input_init(&h, c69_epd_width(epd), c69_epd_height(epd));
	ui_init(keys);

	for (;;) {
		struct pollfd p[20];
		uint32_t next = lv_timer_handler();
		int hold = input_timeout(), n, wait;

		wait = next == LV_NO_TIMER_READY ? -1 : (int)next;
		if (hold >= 0 && (wait < 0 || hold < wait))
			wait = hold;
		p[0] = (struct pollfd){ .fd = c69_epd_fd(epd),
					.events = POLLIN };
		p[1] = (struct pollfd){ .fd = sigpipe[0], .events = POLLIN };
		n = 2 + input_pollfds(p + 2, 17);
		n += bt_pollfd(p + n);
		if (poll(p, n, wait) < 0 && errno != EINTR)
			return 1;
		if (c69_epd_dispatch(epd) < 0) {
			fprintf(stderr, "c69-dashboard: c69-epdd went away\n");
			return 1; /* the service manager starts us again */
		}
		if (c69_epd_has_focus(epd) && !had_focus)
			input_discard();
		had_focus = c69_epd_has_focus(epd);
		input_process();
		bt_process();
		ui_bluetooth();
		if (p[1].revents)
			reap_app();
	}
}
