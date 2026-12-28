// SPDX-License-Identifier: GPL-2.0-only
/* c69-browser: main loop. Sleeps in poll() unless something happened. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "c69_epd.h"
#include "ui.h"

static struct c69_epd *epd;
static lv_area_t box;
static int box_used, flash_next = 1;
static lv_indev_t *keys, *touch;
static uint32_t key_code;
static int key_down, touch_x, touch_y, touch_down;
static volatile sig_atomic_t quit;

static uint32_t tick(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void on_signal(int s) { (void)s; quit = 1; }
void app_quit(void) { quit = 1; }

void app_flash(void)
{
	flash_next = 1;
	lv_obj_invalidate(lv_screen_active());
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
		int page = ui_page_visible();

		/* Pages have pictures in grey, which need dithering. */
		c69_epd_update(epd, box.x1, box.y1, lv_area_get_width(&box),
			       lv_area_get_height(&box),
			       flash_next ? C69_MODE_FULL
			       : page	  ? C69_MODE_PARTIAL
					  : C69_MODE_FAST,
			       page ? 0 : C69_FLAG_NO_DITHER);
		flash_next = 0;
		box_used = 0;
	}
	lv_display_flush_ready(d);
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

static void on_action(enum action a)
{
	if (c69_epd_has_focus(epd))
		ui_action(a);
}

static void on_touch(int x, int y, int down)
{
	if (!c69_epd_has_focus(epd) || (!touch_down && ui_touch(x, y, down)))
		return;
	if (down) {
		touch_x = x;
		touch_y = y;
	}
	touch_down = down;
	lv_indev_read(touch);
}

static const char *setting(const char *name, const char *otherwise)
{
	const char *s = getenv(name);

	return s && *s ? s : otherwise;
}

int main(int argc, char **argv)
{
	const struct input_handler h = { on_action, on_touch };
	const char *engine = setting("C69_BROWSER_ENGINE",
				     "/usr/bin/chromium-headless-shell");
	struct sigaction sa = { .sa_handler = on_signal };
	int had_focus = 0, failed = 0;
	lv_display_t *d;

	if (access(engine, X_OK)) {
		fprintf(stderr, "c69-browser: no %s (apk add "
				"chromium-headless-shell)\n", engine);
		return 127;
	}
	snprintf(config.dir, sizeof(config.dir), "%s",
		 setting("C69_BROWSER_CONFIG", "/root/.config/c69-browser"));
	snprintf(config.search, sizeof(config.search), "%s",
		 setting("C69_BROWSER_SEARCH", config.search));
	config.full_every = atoi(setting("C69_BROWSER_FULL_EVERY", "8"));

	epd = c69_epd_open(NULL);
	if (!epd) {
		perror("c69-browser: cannot reach c69-epdd");
		return 1;
	}
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, SIG_IGN);

	lv_init();
	lv_tick_set_cb(tick);
	d = lv_display_create(c69_epd_width(epd), c69_epd_height(epd));
	lv_display_set_color_format(d, LV_COLOR_FORMAT_L8);
	lv_display_set_buffers_with_stride(
		d, c69_epd_fb(epd), NULL,
		c69_epd_stride(epd) * c69_epd_height(epd), c69_epd_stride(epd),
		LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(d, flush);
	lv_group_set_default(lv_group_create());
	keys = lv_indev_create();
	lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
	lv_indev_set_mode(keys, LV_INDEV_MODE_EVENT);
	lv_indev_set_read_cb(keys, key_read);
	lv_indev_set_group(keys, lv_group_get_default());
	touch = lv_indev_create();
	lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
	lv_indev_set_mode(touch, LV_INDEV_MODE_EVENT);
	lv_indev_set_read_cb(touch, touch_read);
	input_init(&h, c69_epd_width(epd), c69_epd_height(epd));

	if (page_init(&ui_events, engine, setting("C69_BROWSER_USER", "c69web"),
		      setting("C69_BROWSER_DATA", "/var/lib/c69-browser"),
		      setting("C69_BOOKS", "/root/Books")))
		return 1;
	ui_init(argc > 1 ? argv[1] : NULL);

	while (!quit) {
		struct pollfd p[20];
		uint32_t next = lv_timer_handler();
		int wait = next == LV_NO_TIMER_READY ? -1 : (int)next, n;
		const int others[] = { input_timeout(), page_timeout() };

		for (int i = 0; i < 2; i++)
			if (others[i] >= 0 && (wait < 0 || others[i] < wait))
				wait = others[i];
		p[0] = (struct pollfd){ .fd = c69_epd_fd(epd),
					.events = POLLIN };
		p[1] = (struct pollfd){ .fd = page_fd(), .events = POLLIN };
		n = 2 + input_pollfds(p + 2, 18);
		if (poll(p, n, wait) < 0 && errno != EINTR) {
			failed = 1;
			break;
		}
		if (c69_epd_dispatch(epd) < 0) {
			fprintf(stderr, "c69-browser: c69-epdd went away\n");
			failed = 1;
			break;
		}
		if (c69_epd_has_focus(epd) != had_focus) {
			had_focus = !had_focus;
			if (had_focus) {
				input_discard();
				/* c69-epdd brought us back without dithering. */
				lv_obj_invalidate(lv_screen_active());
			}
			page_show(had_focus);
		}
		input_process();
		page_process();
	}
	page_stop_engine();
	c69_epd_close(epd);
	return failed;
}
