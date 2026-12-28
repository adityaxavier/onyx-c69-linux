// SPDX-License-Identifier: GPL-2.0-only
/*
 * Everything around the page: address bar, start screen, menu, keyboard. Like
 * the dashboard, each screen is rebuilt from scratch when something changes,
 * because the display service only drives pixels that differ.
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "misc/lv_text_private.h"
#include "ui.h"

LV_FONT_DECLARE(font_small)
LV_FONT_DECLARE(font_body)
LV_FONT_DECLARE(font_title)
LV_FONT_DECLARE(font_web)

#define I_GLOBE "\xef\x82\xac"
#define I_MARK "\xef\x80\xae"
#define I_BACK "\xef\x81\xa0"
#define I_NEXT "\xef\x81\xa1"
#define I_MENU "\xef\x83\x89"
#define I_SEARCH "\xef\x80\x82"
#define I_SAVE "\xef\x80\x99"
#define I_RELOAD "\xef\x80\xa1"
#define I_SIZE "\xef\x80\xb1"
#define I_EXIT "\xef\x8b\xb5"
#define I_LINK "\xef\x83\x81"
#define I_HOME "\xef\x80\x95"
#define I_ERASER "\xef\x84\xad"
#define I_CHECK "\xef\x80\x8c"
#define I_CROSS "\xef\x80\x8d"
#define I_DELETE "\xef\x95\x9a"

#define PAD 36
#define BAR 72
#define KEYS_H 420
#define MAX_MARKS 40
#define TAP_SLOP 24

enum mode { M_HOME, M_PAGE, M_LINKS, M_TYPE, M_ADDRESS, M_MENU, M_SELECT,
	    M_DIALOG, M_FAIL, M_CLEAR, M_DEAD };

struct browser_config config = { .zoom = 200, .full_every = 8,
	.search = "https://html.duckduckgo.com/html/?q=%s" };

static enum mode mode = M_HOME, below; /* below: what a dialog covers */
static int W, H;
static lv_group_t *group;
static lv_obj_t *list, *canvas, *keyboard, *field, *box_obj;
static lv_draw_buf_t *picture;
static lv_style_t st_row, st_row_on, st_key, st_key_on;
static lv_timer_t *notice_timer;
static char notice[160], fail_url[2048], fail_why[256], message[600];
static int can_cancel;
static char *options[200];
static int noptions, option_at;
static char input[1024];
static int input_fresh; /* the first key replaces what is there */
static int key_set;
static struct link links[MAX_LINKS];
static int nlinks, link_at, want_link; /* 1 first, -1 last on the screen */
static int screens, has_page;
static struct { char url[1024], title[128]; } marks[MAX_MARKS];
static int nmarks;

typedef void (*row_fn)(void *arg);
struct row { row_fn fn; void *arg; };
static struct row rows[260];
static int nrows;

static void go(enum mode m);
static void rebuild(void);

/* ---- bookmarks and settings ---- */

static FILE *open_conf(const char *name, const char *how)
{
	char path[300];

	snprintf(path, sizeof(path), "%s/%s", config.dir, name);
	return fopen(path, how);
}

/* Written aside and renamed, so a flat battery cannot leave half a file. */
static int commit(FILE *f, const char *name)
{
	char a[300], b[300];
	int bad = ferror(f) | fflush(f) | fsync(fileno(f));

	bad |= fclose(f);
	snprintf(a, sizeof(a), "%s/new", config.dir);
	snprintf(b, sizeof(b), "%s/%s", config.dir, name);
	return bad || rename(a, b) ? -1 : 0;
}

static void add_mark(const char *url, const char *title)
{
	if (nmarks == MAX_MARKS)
		return;
	snprintf(marks[nmarks].url, sizeof(marks[0].url), "%s", url);
	snprintf(marks[nmarks].title, sizeof(marks[0].title), "%s", title);
	nmarks++;
}

static void load_files(void)
{
	char s[1400];
	FILE *f = open_conf("bookmarks", "r");
	int z;

	if (f) {
		while (fgets(s, sizeof(s), f)) {
			char *t = strchr(s, '\t');

			s[strcspn(s, "\n")] = 0;
			if (t)
				*t++ = 0;
			if (s[0])
				add_mark(s, t ? t : "");
		}
		fclose(f);
	} else {
		add_mark("https://en.m.wikipedia.org/", "Wikipedia");
		add_mark("https://standardebooks.org/ebooks",
			 "Standard Ebooks");
		add_mark("https://m.gutenberg.org/", "Project Gutenberg");
		add_mark("https://text.npr.org/", "NPR news, text only");
	}
	f = open_conf("zoom", "r");
	if (f) {
		if (fscanf(f, "%d", &z) == 1 && z >= 100 && z <= 400)
			config.zoom = z;
		fclose(f);
	}
}

static int save_marks(void)
{
	FILE *f = open_conf("new", "w");

	if (!f)
		return -1;
	for (int i = 0; i < nmarks; i++)
		fprintf(f, "%s\t%s\n", marks[i].url, marks[i].title);
	return commit(f, "bookmarks");
}

static int find_mark(const char *url)
{
	for (int i = 0; i < nmarks; i++)
		if (!strcmp(marks[i].url, url))
			return i;
	return -1;
}

/* ---- pieces, in the dashboard's style ---- */

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = lv_obj_create(parent);

	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_scrollable(o, false);
	lv_obj_set_clickable(o, false);
	return o;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, const char *s)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_obj_set_style_text_font(l, f, 0);
	lv_label_set_text(l, s);
	return l;
}

static void line(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = box(parent, x, y, w, h);

	lv_obj_set_style_bg_color(o, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

static void dots(lv_obj_t *l, const lv_font_t *f, int w)
{
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w, lv_font_get_line_height(f));
}

/* Only what the fonts can show. Empty if that leaves nothing worth reading. */
static const char *legible(const char *s, char *out, size_t n)
{
	size_t k = 0;
	int lost = 0, kept = 0;
	uint32_t i = 0;

	while (s[i] && k < n - 5) {
		uint32_t start = i, c = lv_text_encoded_next(s, &i);
		lv_font_glyph_dsc_t g;

		if (!c || i == start)
			break;
		if (c == '\n' || c == '\t')
			c = ' ';
		if (c < 32 || !lv_font_get_glyph_dsc(&font_body, &g, c, 0) ||
		    g.is_placeholder) {
			lost++;
		} else if (c < 128) {
			out[k++] = c;
			kept += c != ' ';
		} else {
			memcpy(out + k, s + start, i - start);
			k += i - start;
			kept++;
		}
	}
	out[k] = 0;
	if (lost > kept)
		out[0] = 0;
	return out;
}

static const char *short_url(const char *url)
{
	const char *s = strstr(url, "://");

	s = s ? s + 3 : url;
	return strncmp(s, "www.", 4) ? s : s + 4;
}

static void on_focus(lv_event_t *e)
{
	lv_obj_scroll_to_view(lv_event_get_target(e), LV_ANIM_OFF);
}

static void on_click(lv_event_t *e)
{
	struct row copy = *(struct row *)lv_event_get_user_data(e);

	copy.fn(copy.arg);
}

static void row(const char *icon, const char *title, const char *sub,
		const char *right, row_fn fn, void *arg)
{
	int w = lv_obj_get_width(list), h = sub ? 100 : 74, rw = 0;
	lv_obj_t *o, *l;

	if (nrows == (int)(sizeof(rows) / sizeof(rows[0])))
		return;
	o = lv_obj_create(list);
	lv_obj_remove_style_all(o);
	lv_obj_add_style(o, &st_row, 0);
	lv_obj_add_style(o, &st_row_on, LV_STATE_FOCUSED);
	lv_obj_set_size(o, w, h);
	lv_obj_set_scrollable(o, false);
	lv_obj_set_scroll_on_focus(o, false);
	if (icon) {
		l = text(o, &font_web, icon);
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 16, 0);
	}
	if (right) {
		l = text(o, &font_body, right);
		lv_obj_align(l, LV_ALIGN_RIGHT_MID, -16, 0);
		lv_obj_update_layout(l);
		rw = lv_obj_get_width(l) + 32;
	}
	l = text(o, &font_body, title);
	dots(l, &font_body, w - 80 - 16 - rw);
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 80, sub ? -18 : 0);
	if (sub) {
		l = text(o, &font_small, sub);
		dots(l, &font_small, w - 80 - 16 - rw);
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 80, 22);
	}
	rows[nrows] = (struct row){ fn, arg };
	lv_obj_add_event_cb(o, on_focus, LV_EVENT_FOCUSED, NULL);
	lv_obj_add_event_cb(o, on_click, LV_EVENT_CLICKED, &rows[nrows]);
	lv_group_add_obj(group, o);
	nrows++;
}

static void note(const char *s)
{
	lv_obj_t *l = text(list, &font_body, s);

	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, lv_obj_get_width(list));
	lv_obj_set_style_pad_all(l, 16, 0);
	lv_obj_set_style_text_line_space(l, 6, 0);
}

static void show_notice(void)
{
	lv_obj_t *scr = lv_screen_active(), *o, *l;

	if (!notice[0])
		return;
	o = box(scr, 0, H - 64, W, 64);
	lv_obj_set_style_bg_color(o, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_text_color(o, lv_color_white(), 0);
	l = text(o, &font_small, notice);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_size(l, W - 40, lv_font_get_line_height(&font_small));
	lv_obj_center(l);
}

static void notice_over(lv_timer_t *t)
{
	lv_timer_pause(t);
	notice[0] = 0;
	rebuild();
}

static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(notice, sizeof(notice), fmt, ap);
	va_end(ap);
	lv_timer_reset(notice_timer);
	lv_timer_resume(notice_timer);
	rebuild();
}

/* ---- actions ---- */

static void set_view(void)
{
	page_set_view(W, H - BAR - (mode == M_TYPE ? KEYS_H : 0),
		      config.zoom / 100.0);
}

static void open_url(const char *url)
{
	has_page = 1;
	go(M_PAGE);
	page_open(url);
}

/* An address if it can be one, otherwise words to search for. */
static void open_typed(const char *s)
{
	char q[sizeof(input) * 3 + 1], *url, *at;
	size_t k = 0;

	while (*s == ' ')
		s++;
	if (!*s)
		return;
	if (!strncasecmp(s, "http://", 7) || !strncasecmp(s, "https://", 8) ||
	    (!strchr(s, ' ') && !strstr(s, "://") &&
	     ((strchr(s, '.') && s[strlen(s) - 1] != '.') ||
	      !strncmp(s, "localhost", 9)))) {
		open_url(s);
		return;
	}
	for (; *s; s++) {
		unsigned char c = *s;

		if (strchr("-_.~", c) || (c >= '0' && c <= '9') ||
		    (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
			q[k++] = c;
		else
			k += sprintf(q + k, "%%%02X", c);
	}
	q[k] = 0;
	at = strstr(config.search, "%s");
	if (at && asprintf(&url, "%.*s%s%s", (int)(at - config.search),
			   config.search, q, at + 2) >= 0) {
		open_url(url);
		free(url);
	}
}

static void act_home(void *a) { (void)a; go(M_HOME); }
static void act_page(void *a) { (void)a; go(M_PAGE); }
static void act_menu(void *a) { (void)a; go(M_MENU); }
static void act_quit(void *a) { (void)a; app_quit(); }

static void act_address(void *a)
{
	(void)a;
	snprintf(input, sizeof(input), "%s", has_page ? page_url() : "");
	input_fresh = 1;
	key_set = 0;
	go(M_ADDRESS);
}

static void act_mark(void *a) { open_url(marks[(intptr_t)a].url); }
static void act_back(void *a) { (void)a; go(M_PAGE); page_back(); }
static void act_forward(void *a) { (void)a; go(M_PAGE); page_forward(); }

static void act_reload(void *a)
{
	(void)a;
	go(M_PAGE);
	if (page_loading())
		page_stop();
	else
		page_reload();
}

static void act_retry(void *a)
{
	(void)a;
	open_url(fail_url);
}

static void act_find(void *a)
{
	(void)a;
	go(M_PAGE);
	want_link = 1;
	page_find_links();
}

static void act_toggle_mark(void *a)
{
	int i = find_mark(page_url());

	(void)a;
	if (i >= 0) {
		memmove(&marks[i], &marks[i + 1],
			(nmarks - i - 1) * sizeof(marks[0]));
		nmarks--;
	} else if (nmarks == MAX_MARKS) {
		go(M_PAGE);
		say("There is no room for more bookmarks");
		return;
	} else {
		add_mark(page_url(), page_title());
		for (char *s = marks[nmarks - 1].title; *s; s++)
			if ((unsigned char)*s < 32)
				*s = ' ';
	}
	go(M_PAGE);
	if (save_marks())
		say("Could not save the bookmarks");
	else
		say(i >= 0 ? "Bookmark removed" : "Bookmark added");
}

static void act_zoom(void *a)
{
	static const int steps[] = { 150, 175, 200, 250, 300 };
	int i = 0;
	FILE *f;

	(void)a;
	while (i < 5 && steps[i] <= config.zoom)
		i++;
	config.zoom = steps[i % 5];
	f = open_conf("new", "w");
	if (f) {
		fprintf(f, "%d\n", config.zoom);
		commit(f, "zoom");
	}
	set_view();
	rebuild();
}

static void act_save(void *a)
{
	(void)a;
	go(M_PAGE);
	say("Saving the page...");
	page_save();
}

static void act_flash(void *a)
{
	(void)a;
	go(M_PAGE);
	app_flash();
}

static void act_ask_clear(void *a) { (void)a; go(M_CLEAR); }

static void act_clear(void *a)
{
	(void)a;
	page_clear_data();
	go(M_PAGE);
	say("Browsing data cleared");
}

static void act_choose(void *a)
{
	page_choose((int)(intptr_t)a);
	go(M_PAGE);
}

static void act_answer(void *a)
{
	page_answer((int)(intptr_t)a);
	go(below);
}

static void leave(void) /* the way back from any screen */
{
	switch (mode) {
	case M_HOME:
		if (has_page)
			go(M_PAGE);
		else
			app_quit();
		break;
	case M_PAGE:
		go(M_MENU);
		break;
	case M_TYPE:
		page_leave_field();
		go(M_PAGE);
		break;
	case M_DIALOG:
		act_answer((void *)(intptr_t)!can_cancel);
		break;
	case M_FAIL:
		go(M_HOME);
		break;
	case M_DEAD:
		app_quit();
		break;
	case M_CLEAR:
		go(M_MENU);
		break;
	default:
		go(has_page ? M_PAGE : M_HOME);
	}
}

static void on_bar(lv_event_t *e)
{
	switch ((intptr_t)lv_event_get_user_data(e)) {
	case 0: page_back(); break;
	case 1: act_address(NULL); break;
	case 2: act_menu(NULL); break;
	case 3: leave(); break;
	}
}

/* ---- links with the buttons ---- */

static void show_link(void)
{
	struct link *l = &links[link_at];

	if (!box_obj) {
		/* In a frame of its own, so it stays off the address bar. */
		box_obj = box(box(lv_screen_active(), 0, BAR, W, H - BAR), 0, 0,
			      1, 1);
		lv_obj_set_style_border_width(box_obj, 4, 0);
		lv_obj_set_style_border_color(box_obj, lv_color_black(), 0);
		lv_obj_set_style_outline_width(box_obj, 3, 0);
		lv_obj_set_style_outline_color(box_obj, lv_color_white(), 0);
	}
	lv_obj_set_pos(box_obj, LV_MAX(0, l->x - 6), l->y - 6);
	lv_obj_set_size(box_obj, LV_MIN(W, l->w + 12), l->h + 12);
}

static void on_links(const struct link *l, int n)
{
	int first = want_link >= 0;

	want_link = 0;
	if (mode != M_PAGE && mode != M_LINKS)
		return;
	if (!n) {
		if (mode == M_LINKS)
			go(M_PAGE);
		say("There are no links on this part of the page");
		return;
	}
	memcpy(links, l, n * sizeof(*l));
	nlinks = n;
	link_at = first ? 0 : n - 1;
	go(M_LINKS);
}

static void turn(int dir)
{
	page_scroll(dir);
}

static void move_link(int dir)
{
	if (link_at + dir >= 0 && link_at + dir < nlinks) {
		link_at += dir;
		show_link();
		return;
	}
	want_link = dir; /* carry on with the next screen's links */
	page_scroll(dir);
}

static void on_scrolled(int moved)
{
	if (moved < 0) {
		say("There is no other page to go to");
		return;
	}
	if (want_link) {
		if (moved) {
			page_find_links();
		} else {
			want_link = 0;
			say("This is the end of the page");
		}
		return;
	}
	if (moved && config.full_every && ++screens >= config.full_every)
		app_flash(), screens = 0;
}

/* ---- keyboard ---- */

#define K_SHIFT "ABC"
#define K_SMALL "abc"
#define K_SYM "#+"
#define K_SPACE "Space"
#define K_GO "Go"
#define K_ENTER "Enter"

#define ROW_123 "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n"
#define LAST(go) "\n", I_CROSS, "/", K_SPACE, I_DELETE, go, ""
#define SMALL(go) { ROW_123, \
	"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n", \
	"a", "s", "d", "f", "g", "h", "j", "k", "l", "-", "\n", \
	"z", "x", "c", "v", "b", "n", "m", ".", K_SHIFT, K_SYM, LAST(go) }
#define CAPS(go) { ROW_123, \
	"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n", \
	"A", "S", "D", "F", "G", "H", "J", "K", "L", "_", "\n", \
	"Z", "X", "C", "V", "B", "N", "M", ".", K_SMALL, K_SYM, LAST(go) }
#define SYM(go) { "!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n", \
	"-", "_", "=", "+", "[", "]", "{", "}", "\\", "|", "\n", \
	";", ":", "'", "\"", ",", ".", "<", ">", "?", "~", "\n", \
	"`", "\xc2\xa3", "\xe2\x82\xac", K_SMALL, K_SHIFT, LAST(go) }

static const char *const maps[2][3][60] = {
	{ SMALL(K_ENTER), CAPS(K_ENTER), SYM(K_ENTER) },
	{ SMALL(K_GO), CAPS(K_GO), SYM(K_GO) },
};

static void show_input(void)
{
	/* The end is what one is typing, so keep that in view. */
	const char *s = input;
	size_t n = strlen(s);

	if (n > 110) {
		s += n - 110;
		while ((*s & 0xc0) == 0x80)
			s++;
	}
	lv_label_set_text_fmt(field, "%s_", s);
}

static void key_pressed(lv_event_t *e)
{
	lv_obj_t *kb = lv_event_get_target(e);
	uint32_t sel = lv_buttonmatrix_get_selected_button(kb);
	const char *k = sel == LV_BUTTONMATRIX_BUTTON_NONE
				? NULL : lv_buttonmatrix_get_button_text(kb, sel);
	size_t n = strlen(input);
	int address = mode == M_ADDRESS;

	if (!k)
		return;
	if (!strcmp(k, K_SPACE))
		k = " ";
	if (!strcmp(k, K_SHIFT) || !strcmp(k, K_SMALL) || !strcmp(k, K_SYM)) {
		key_set = !strcmp(k, K_SHIFT) ? 1 : !strcmp(k, K_SYM) ? 2 : 0;
		lv_buttonmatrix_set_map(kb, maps[address][key_set]);
	} else if (!strcmp(k, I_CROSS)) {
		leave();
	} else if (!strcmp(k, K_GO)) {
		open_typed(input);
	} else if (!strcmp(k, K_ENTER)) {
		page_key("Enter");
	} else if (!address) {
		if (!strcmp(k, I_DELETE))
			page_key("Backspace");
		else
			page_type(k);
	} else {
		if (!strcmp(k, I_DELETE)) {
			/* Whole characters, and all of an untouched address. */
			while (n && (input[--n] & 0xc0) == 0x80)
				;
			input[input_fresh ? 0 : n] = 0;
		} else {
			if (input_fresh)
				input[n = 0] = 0;
			if (n + strlen(k) < sizeof(input))
				strcpy(input + n, k);
		}
		input_fresh = 0;
		show_input();
	}
}

static void build_keyboard(lv_obj_t *scr)
{
	lv_obj_t *back = box(scr, 0, H - KEYS_H, W, KEYS_H);

	lv_obj_set_style_bg_color(back, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
	line(back, 0, 0, W, 3);
	keyboard = lv_buttonmatrix_create(back);
	lv_obj_remove_style_all(keyboard);
	lv_buttonmatrix_set_map(keyboard, maps[mode == M_ADDRESS][key_set]);
	lv_obj_set_pos(keyboard, 10, 12);
	lv_obj_set_size(keyboard, W - 20, KEYS_H - 20);
	lv_obj_set_style_pad_gap(keyboard, 6, 0);
	lv_obj_add_style(keyboard, &st_key, LV_PART_ITEMS);
	lv_obj_add_style(keyboard, &st_key_on,
			 LV_PART_ITEMS | LV_STATE_FOCUSED);
	lv_obj_add_style(keyboard, &st_key_on,
			 LV_PART_ITEMS | LV_STATE_PRESSED);
	lv_obj_add_event_cb(keyboard, key_pressed, LV_EVENT_VALUE_CHANGED,
			    NULL);
	lv_group_add_obj(group, keyboard);
	lv_group_focus_obj(keyboard);
	lv_buttonmatrix_set_selected_button(keyboard, 10);
}

/* ---- screens ---- */

static lv_obj_t *bar_button(lv_obj_t *scr, int x, int w, const char *icon,
			    int what)
{
	lv_obj_t *o = box(scr, x, 0, w, BAR - 3);

	lv_obj_set_clickable(o, true);
	lv_obj_add_event_cb(o, on_bar, LV_EVENT_CLICKED,
			    (void *)(intptr_t)what);
	if (icon)
		lv_obj_center(text(o, &font_web, icon));
	return o;
}

static void build_bar(lv_obj_t *scr, const char *title)
{
	lv_obj_t *o, *l;
	char s[200];

	line(scr, 0, BAR - 3, W, 3);
	if (title) {
		l = text(scr, &font_title, title);
		dots(l, &font_title, W - PAD - 100);
		lv_obj_set_pos(l, PAD,
			       (BAR - 3 - lv_font_get_line_height(&font_title)) /
				       2);
		bar_button(scr, W - 90, 90, I_CROSS, 3);
		return;
	}
	bar_button(scr, 0, 80, I_BACK, 0);
	o = bar_button(scr, 84, W - 168, NULL, 1);
	lv_obj_set_height(o, BAR - 19);
	lv_obj_set_y(o, 8);
	lv_obj_set_style_border_width(o, 2, 0);
	lv_obj_set_style_border_color(o, lv_color_black(), 0);
	l = text(o, &font_small,
		 page_loading() ? "Loading..."
				: legible(page_title(), s, sizeof(s))[0]
					  ? s : short_url(page_url()));
	dots(l, &font_small, W - 168 - 32);
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 14, 0);
	bar_button(scr, W - 80, 80, I_MENU, 2);
}

static void build_home(void)
{
	row(I_SEARCH, "Search or type an address", NULL, NULL, act_address,
	    NULL);
	if (has_page)
		row(I_GLOBE, "Back to the page", short_url(page_url()), NULL,
		    act_page, NULL);
	for (int i = 0; i < nmarks; i++) {
		char s[160];
		const char *u = short_url(marks[i].url);

		legible(marks[i].title, s, sizeof(s));
		row(I_MARK, s[0] ? s : u, u, NULL, act_mark,
		    (void *)(intptr_t)i);
	}
	row(I_EXIT, "Close the browser", NULL, NULL, act_quit, NULL);
}

static void build_menu(void)
{
	char s[16];

	row(I_BACK, "Back", NULL, NULL, act_back, NULL);
	row(I_NEXT, "Forward", NULL, NULL, act_forward, NULL);
	row(I_LINK, "Pick a link with the buttons", NULL, NULL, act_find, NULL);
	row(I_SEARCH, "Search or type an address", NULL, NULL, act_address,
	    NULL);
	row(I_HOME, "Bookmarks", NULL, NULL, act_home, NULL);
	row(I_MARK, find_mark(page_url()) >= 0 ? "Remove this bookmark"
					       : "Bookmark this page",
	    NULL, NULL, act_toggle_mark, NULL);
	row(page_loading() ? I_CROSS : I_RELOAD,
	    page_loading() ? "Stop loading" : "Load again", NULL, NULL,
	    act_reload, NULL);
	snprintf(s, sizeof(s), "%d%%", config.zoom / 2);
	row(I_SIZE, "Text size", NULL, s, act_zoom, NULL);
	row(I_SAVE, "Save page to your books", NULL, NULL, act_save, NULL);
	row(I_ERASER, "Clear ghosting", NULL, NULL, act_flash, NULL);
	row(I_CROSS, "Clear browsing data", NULL, NULL, act_ask_clear, NULL);
	row(I_EXIT, "Close the browser", NULL, NULL, act_quit, NULL);
}

static void build_address(lv_obj_t *scr)
{
	lv_obj_t *o = box(scr, PAD, BAR + 40, W - 2 * PAD, 190);

	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_pad_all(o, 14, 0);
	field = text(o, &font_body, "");
	lv_label_set_long_mode(field, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(field, LV_PCT(100));
	show_input();
	build_keyboard(scr);
}

static void rebuild(void)
{
	lv_obj_t *scr = lv_screen_active();
	int with_page = mode == M_PAGE || mode == M_LINKS || mode == M_TYPE;
	int at = -1, scroll = list ? lv_obj_get_scroll_y(list) : 0;
	uint32_t key = keyboard ? lv_buttonmatrix_get_selected_button(keyboard)
				: LV_BUTTONMATRIX_BUTTON_NONE;
	static enum mode built = M_DEAD;

	if (mode == built)
		for (int i = 0; i < nrows; i++)
			if (lv_group_get_obj_by_index(group, i) ==
			    lv_group_get_focused(group))
				at = i;
	lv_group_remove_all_objs(group);
	lv_obj_clean(scr);
	list = canvas = keyboard = field = box_obj = NULL;
	nrows = 0;

	if (with_page) {
		canvas = lv_canvas_create(scr);
		lv_canvas_set_draw_buf(canvas, picture);
		lv_obj_set_pos(canvas, 0, BAR);
		build_bar(scr, NULL);
		if (mode == M_LINKS)
			show_link();
		if (mode == M_TYPE)
			build_keyboard(scr);
	} else {
		static const char *const titles[] = {
			[M_HOME] = "Web browser", [M_ADDRESS] = "Go to",
			[M_MENU] = "Menu", [M_SELECT] = "Choose one",
			[M_DIALOG] = "The page says", [M_FAIL] = "No page",
			[M_CLEAR] = "Clear browsing data?",
			[M_DEAD] = "Web browser" };
		char s[160];

		build_bar(scr, titles[mode]);
		list = box(scr, PAD, BAR + 8, W - 2 * PAD, H - BAR - 16);
		lv_obj_set_scrollable(list, true);
		lv_obj_set_scroll_momentum(list, false);
		lv_obj_set_scroll_elastic(list, false);
		lv_obj_set_scroll_dir(list, LV_DIR_VER);
		lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
		lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
		lv_obj_update_layout(scr);
		switch (mode) {
		case M_HOME: build_home(); break;
		case M_MENU: build_menu(); break;
		case M_ADDRESS: build_address(scr); break;
		case M_SELECT:
			for (int i = 0; i < noptions; i++)
				row(i == option_at ? I_CHECK : NULL,
				    legible(options[i], s, sizeof(s))[0]
					    ? s : "(cannot be shown)",
				    NULL, NULL, act_choose,
				    (void *)(intptr_t)i);
			break;
		case M_DIALOG:
			note(message);
			row(I_CHECK, "OK", NULL, NULL, act_answer, (void *)1);
			if (can_cancel)
				row(I_CROSS, "Cancel", NULL, NULL, act_answer,
				    (void *)0);
			break;
		case M_FAIL:
			note(fail_why);
			row(I_RELOAD, "Try again", short_url(fail_url), NULL,
			    act_retry, NULL);
			row(I_SEARCH, "Search or type an address", NULL, NULL,
			    act_address, NULL);
			row(I_HOME, "Bookmarks", NULL, NULL, act_home, NULL);
			row(I_EXIT, "Close the browser", NULL, NULL, act_quit,
			    NULL);
			break;
		case M_CLEAR:
			note("This signs you out of web sites. Bookmarks and "
			     "saved files stay.");
			row(I_BACK, "Cancel", NULL, NULL, act_menu, NULL);
			row(I_ERASER, "Clear it", NULL, NULL, act_clear, NULL);
			break;
		case M_DEAD:
			note("The browser engine has stopped. Close the browser "
			     "and open it again.");
			row(I_EXIT, "Close", NULL, NULL, act_quit, NULL);
			break;
		default: break;
		}
		lv_obj_update_layout(scr);
	}
	if (keyboard && mode == built && key != LV_BUTTONMATRIX_BUTTON_NONE)
		lv_buttonmatrix_set_selected_button(keyboard, key);
	if (mode == M_SELECT && built != M_SELECT)
		at = option_at;
	if (at >= 0 && at < nrows) {
		lv_obj_scroll_to_y(list, scroll, LV_ANIM_OFF);
		lv_group_focus_obj(lv_group_get_obj_by_index(group, at));
	}
	built = mode;
	show_notice();
}

static void go(enum mode m)
{
	mode = m;
	want_link = 0;
	set_view();
	rebuild();
}

/* ---- from the page ---- */

static void on_changed(void)
{
	if (mode == M_LINKS && page_loading())
		go(M_PAGE);
	else if (mode == M_PAGE || mode == M_TYPE || mode == M_MENU)
		rebuild();
}

/*
 * The panel shows only black and white for now. Dithering keeps pictures
 * recognisable but frays letters, so text on a light ground is made plain
 * black and white here. The rest gets more contrast and stays grey, for the
 * display service to dither. Drop this once the panel can do greys.
 *
 * Text is told from pictures by its ground: much of it is one colour.
 */
#define BLOCK 8

static void prepare(uint8_t *px, int stride, int w, int h)
{
	static struct { uint8_t max, flat, min; } sum[256][256];
	int bw = LV_MIN((w + BLOCK - 1) / BLOCK, 256);
	int bh = LV_MIN(h / BLOCK, 256);

#define PIXEL(bx, by, i) \
	px[((by) * BLOCK + (i) / BLOCK) * stride + \
	   LV_MIN((bx) * BLOCK + (i) % BLOCK, w - 1)]

	for (int by = 0; by < bh; by++)
		for (int bx = 0; bx < bw; bx++) {
			int max = 0, min = 255, flat = 0;

			for (int i = 0; i < BLOCK * BLOCK; i++) {
				int v = PIXEL(bx, by, i);

				max = LV_MAX(max, v);
				min = LV_MIN(min, v);
			}
			for (int i = 0; i < BLOCK * BLOCK; i++)
				flat += PIXEL(bx, by, i) >= max - 4;
			sum[by][bx].max = max;
			sum[by][bx].flat = flat;
			sum[by][bx].min = min;
		}
	for (int by = 0; by < bh; by++)
		for (int bx = 0; bx < bw; bx++) {
			int max = 0, min = 255, flat = 0, n = 0, cut = 0;

			for (int y = LV_MAX(by - 1, 0); y <= by + 1; y++)
				for (int x = LV_MAX(bx - 1, 0); x <= bx + 1; x++) {
					if (y >= bh || x >= bw)
						continue;
					if (sum[y][x].max > max + 4)
						flat = 0;
					max = LV_MAX(max, sum[y][x].max);
					if (sum[y][x].max >= max - 4)
						flat += sum[y][x].flat;
					min = LV_MIN(min, sum[y][x].min);
					n += BLOCK * BLOCK;
				}
			if (max >= 224 && flat * 100 > n * 28)
				cut = LV_CLAMP(128, (min + max) / 2, 208);
			for (int i = 0; i < BLOCK * BLOCK; i++) {
				uint8_t *p = &PIXEL(bx, by, i);

				if (bx * BLOCK + i % BLOCK >= w)
					continue;
				*p = cut ? (*p < cut ? 0 : 255)
					 : LV_CLAMP(0, (*p - 40) * 255 / 200,
						    255);
			}
		}
#undef PIXEL
}

static void on_frame(const uint8_t *px, int w, int h)
{
	int stride = picture->header.stride, rows = picture->header.h;

	memset(picture->data, 255, (size_t)stride * rows);
	for (int y = 0; y < h && y < rows; y++)
		for (int x = 0; x < w && x < W; x++) {
			const uint8_t *p = px + 4 * ((size_t)y * w + x);

			picture->data[y * stride + x] =
				(p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
		}
	prepare(picture->data, stride, W, rows);
	if (canvas)
		lv_obj_invalidate(canvas);
}

static void on_editing(int on)
{
	if (on && mode == M_PAGE) {
		key_set = 0;
		go(M_TYPE);
		page_reveal();
	} else if (!on && mode == M_TYPE) {
		go(M_PAGE);
	}
}

static void on_select(char **names, int n, int at)
{
	for (int i = 0; i < noptions; i++)
		free(options[i]);
	noptions = 0;
	for (int i = 0; i < n; i++)
		if ((options[noptions] = strdup(names[i])))
			noptions++;
	option_at = at;
	if (n && (mode == M_PAGE || mode == M_LINKS || mode == M_TYPE))
		go(M_SELECT);
}

static void on_dialog(const char *s, int cancel)
{
	if (!legible(s, message, sizeof(message))[0])
		strcpy(message, "(a message that cannot be shown here)");
	can_cancel = cancel;
	below = has_page ? M_PAGE : M_HOME;
	go(M_DIALOG);
}

static void on_failed(const char *url, const char *why)
{
	snprintf(fail_url, sizeof(fail_url), "%s", url);
	snprintf(fail_why, sizeof(fail_why), "%s", why);
	if (mode != M_HOME && mode != M_ADDRESS)
		go(M_FAIL);
}

static void on_crashed(void)
{
	on_failed(page_url(), "This page stopped working. It may need more "
			      "memory than this device has.");
}

static void on_saved(const char *name, int ok, int is_book)
{
	char s[100];

	if (!legible(name, s, sizeof(s))[0])
		strcpy(s, "the file");
	if (!ok)
		say("Could not save %s", s);
	else
		say(is_book ? "In your books: %s" : "In Downloads: %s", s);
}

static void on_download(const char *name)
{
	char s[100];

	say("Downloading %s", legible(name, s, sizeof(s)));
}

static void on_dead(void)
{
	has_page = 0;
	go(M_DEAD);
}

const struct page_events ui_events = {
	.changed = on_changed, .frame = on_frame, .editing = on_editing,
	.select = on_select, .dialog = on_dialog, .failed = on_failed,
	.crashed = on_crashed, .links = on_links, .scrolled = on_scrolled,
	.saved = on_saved, .download_started = on_download, .dead = on_dead,
};

/* ---- buttons and touch ---- */

void ui_action(enum action a)
{
	int dir = a == ACT_NEXT || a == ACT_NEXT_HELD ? 1 : -1;
	int held = a == ACT_NEXT_HELD || a == ACT_PREV_HELD;

	if (a == ACT_BACK) {
		leave();
	} else if (a == ACT_POWER) {
		if (mode == M_PAGE || mode == M_LINKS)
			go(M_MENU);
	} else if (mode == M_PAGE) {
		if (a == ACT_SELECT)
			act_find(NULL);
		else
			turn(dir);
	} else if (mode == M_LINKS) {
		if (a == ACT_SELECT) {
			struct link l = links[link_at];

			go(M_PAGE);
			page_tap(l.x + l.w / 2, l.y + l.h / 2);
		} else if (held) {
			want_link = dir;
			page_scroll(dir);
		} else {
			move_link(dir);
		}
	} else if (a == ACT_SELECT) {
		app_send_key(LV_KEY_ENTER);
	} else if (keyboard) {
		app_send_key(held ? (dir > 0 ? LV_KEY_DOWN : LV_KEY_UP)
				  : (dir > 0 ? LV_KEY_RIGHT : LV_KEY_LEFT));
	} else {
		app_send_key(dir > 0 ? LV_KEY_NEXT : LV_KEY_PREV);
	}
}

int ui_touch(int x, int y, int down)
{
	static int on, x0, y0, xn, yn;
	static uint32_t t0;
	int dx, dy;

	if (down && !on) {
		if (!(mode == M_PAGE || mode == M_LINKS || mode == M_TYPE) ||
		    y < BAR || (mode == M_TYPE && y >= H - KEYS_H))
			return 0;
		on = 1;
		x0 = xn = x;
		y0 = yn = y;
		t0 = lv_tick_get();
		return 1;
	}
	if (!on)
		return 0;
	if (down) {
		xn = x;
		yn = y;
		return 1;
	}
	on = 0;
	dx = xn - x0;
	dy = yn - y0;
	if (mode == M_LINKS)
		go(M_PAGE);
	if (abs(dx) < TAP_SLOP && abs(dy) < TAP_SLOP)
		page_tap(x0, y0 - BAR);
	else if (abs(dy) < abs(dx))
		dx > W / 4 ? page_back() : dx < -W / 4 ? page_forward() : (void)0;
	else if (lv_tick_elaps(t0) < 350)
		turn(dy < 0 ? 1 : -1); /* a flick turns the page */
	else
		page_scroll_by(-dy);
	return 1;
}

int ui_page_visible(void)
{
	return canvas != NULL;
}

void ui_init(const char *url)
{
	lv_obj_t *scr = lv_screen_active();

	W = lv_obj_get_width(scr);
	H = lv_obj_get_height(scr);
	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_set_style_text_color(scr, lv_color_black(), 0);
	lv_obj_set_scrollable(scr, false);
	picture = lv_draw_buf_create(W, H - BAR, LV_COLOR_FORMAT_L8, 0);
	memset(picture->data, 255, picture->data_size);

	lv_style_init(&st_row);
	lv_style_set_border_side(&st_row, LV_BORDER_SIDE_BOTTOM);
	lv_style_set_border_width(&st_row, 1);
	lv_style_set_border_color(&st_row, lv_color_black());
	lv_style_init(&st_row_on);
	lv_style_set_bg_color(&st_row_on, lv_color_black());
	lv_style_set_bg_opa(&st_row_on, LV_OPA_COVER);
	lv_style_set_text_color(&st_row_on, lv_color_white());
	lv_style_init(&st_key);
	lv_style_set_text_font(&st_key, &font_body);
	lv_style_set_border_width(&st_key, 2);
	lv_style_set_border_color(&st_key, lv_color_black());
	lv_style_set_bg_opa(&st_key, LV_OPA_COVER);
	lv_style_set_bg_color(&st_key, lv_color_white());
	lv_style_init(&st_key_on);
	lv_style_set_bg_color(&st_key_on, lv_color_black());
	lv_style_set_text_color(&st_key_on, lv_color_white());

	group = lv_group_get_default();
	notice_timer = lv_timer_create(notice_over, 5000, NULL);
	lv_timer_pause(notice_timer);
	load_files();
	set_view();
	if (!url || !*url) {
		go(M_HOME);
	} else if (url[0] == '/' || !strncmp(url, "file://", 7)) {
		has_page = 1;
		go(M_PAGE);
		if (page_open_file(url[0] == '/' ? url : url + 7)) {
			has_page = 0;
			go(M_HOME);
			say("This file could not be opened");
		}
	} else {
		open_typed(url);
	}
}
