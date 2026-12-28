/* SPDX-License-Identifier: GPL-2.0-only */
/* The open web pages: a stack, because links can open new ones. The top one
 * is shown; going back past its start closes it. */
#ifndef PAGE_H
#define PAGE_H
#include <stdint.h>

#define MAX_LINKS 200
struct link { int x, y, w, h; }; /* panel pixels from the top of the page */

/* What the user interface wants to hear about. */
struct page_events {
	void (*changed)(void); /* address, title or loading */
	void (*frame)(const uint8_t *rgba, int w, int h); /* a new picture */
	void (*editing)(int on); /* a text field got or lost the cursor */
	void (*select)(char **options, int n, int at);
	void (*dialog)(const char *message, int can_cancel);
	void (*failed)(const char *address, const char *why);
	void (*crashed)(void);
	void (*links)(const struct link *l, int n);
	void (*scrolled)(int moved); /* -1: no page to go back or on to */
	void (*saved)(const char *name, int ok, int is_book);
	void (*download_started)(const char *name);
	void (*dead)(void); /* the browser engine ended */
};

int page_init(const struct page_events *e, const char *engine,
	      const char *user, const char *dir, const char *books);
int page_fd(void);
void page_process(void);
int page_timeout(void); /* ms until page_process() has work, or -1 */
void page_stop_engine(void);

/* Size in panel pixels, and how many of them make one CSS pixel. */
void page_set_view(int w, int h, double scale);
void page_show(int on); /* off: draw nothing, we are not on the screen */

int page_ready(void);
const char *page_url(void);
const char *page_title(void);
int page_loading(void);

void page_open(const char *url);
int page_open_file(const char *path); /* a local .html file */
void page_back(void);
void page_forward(void);
void page_reload(void);
void page_stop(void);
void page_scroll(int direction); /* one screen */
void page_scroll_by(int dy);     /* panel pixels */
void page_tap(int x, int y);
void page_find_links(void);
void page_type(const char *utf8);
void page_key(const char *name); /* Enter, Backspace */
void page_reveal(void);          /* brings the text field into view */
void page_leave_field(void);
void page_choose(int option);
void page_answer(int ok);
void page_save(void); /* as a PDF among the books */
void page_clear_data(void);
#endif
