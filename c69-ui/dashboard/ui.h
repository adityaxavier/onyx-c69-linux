/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UI_H
#define UI_H
#include "input.h"
#include "lvgl.h"

enum app { APP_READER, APP_BROWSER };

/* ui.c */
void ui_init(lv_indev_t *keys);
void ui_action(enum action a);
void ui_app_closed(enum app a, int status);
void ui_bluetooth(void);

/* main.c */
void app_new_screen(void);
void app_clean_screen(void);
void app_finish_drawing(void);
/* path may be NULL. The app is in front until it exits. */
int app_start(enum app a, const char *path);
void app_send_key(uint32_t key);
#endif
