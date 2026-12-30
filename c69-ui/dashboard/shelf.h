/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The home screen: the current book, then every book, PDF, comic and picture
 * as a shelf of covers. It fills the screen below the status bar and knows
 * nothing about the other pages.
 */
#ifndef SHELF_H
#define SHELF_H
#include "lvgl.h"

struct shelf_handler {
	void (*open)(const char *path); /* start the reader with this file */
	void (*menu)(void);             /* the Menu button was chosen */
};

void shelf_init(const struct shelf_handler *h);
/* Draws into area, an empty plain box, and adds its items to group in reading
 * order. Puts the focus back where it was. Call it on every rebuild. */
void shelf_build(lv_obj_t *area, lv_group_t *group);
/* Starts looking for new files and reading progress in the background. Call it
 * at start-up, when the reader closes and when a card is mounted or removed. */
void shelf_refresh(void);
/* Call about every two seconds. 1 if the shelf changed: rebuild the page. */
int shelf_poll(void);
#endif
