/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BROWSER_UI_H
#define BROWSER_UI_H
#include "input.h"
#include "lvgl.h"
#include "page.h"

/* Provided by main.c */
void app_send_key(uint32_t k);
void app_flash(void); /* the next refresh clears all ghosting */
void app_quit(void);

struct browser_config {
	int zoom;	  /* percent */
	int full_every;	  /* flash after this many screens, 0: never */
	char search[256]; /* %s is replaced by the words */
	char dir[256];	  /* settings and bookmarks */
};
extern struct browser_config config;

extern const struct page_events ui_events;
void ui_init(const char *url);
void ui_action(enum action a);
/* 1 if the touch was for the page and is dealt with. */
int ui_touch(int x, int y, int down);
int ui_page_visible(void); /* there may be pictures on the screen */
#endif
