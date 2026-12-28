/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UI_H
#define UI_H
#include "input.h"
#include "lvgl.h"

/* ui.c */
void ui_init(lv_indev_t *keys);
void ui_action(enum action a);
void ui_reader_closed(int status);

/* main.c */
void app_new_screen(void);
void app_clean_screen(void);
void app_finish_drawing(void);
int app_start_reader(void);
void app_send_key(uint32_t key);
#endif
