// SPDX-License-Identifier: GPL-2.0-only
/*
 * The Shelf. The reader's indexer ("c69-reader --index") finds the files and
 * draws covers and titles into a cache folder; share/index.lua of c69-reader
 * describes the files. This only lays them out, so it can show every format
 * and every script the reader can.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shelf.h"
#include "sys.h"
#include "ui.h"

LV_FONT_DECLARE(font_small)
LV_FONT_DECLARE(font_body)

#define CACHE "/var/cache/c69-shelf"
#define PAD 36
#define COLS 4
#define TILE_W 154
#define TILE_H 206
#define BAR_H 8
#define ROW_H (TILE_H + 8 + BAR_H + 20)
#define TOP_H 46
#define CARD_Y 66
#define CARD_H 302
#define GRID_Y (CARD_Y + CARD_H + 22)
#define NAME_Y 872
#define IMAGES 48

enum kind { BOOK, PDF, COMIC, PICTURE };
enum tab { ALL, BOOKS, PDFS, PICTURES, TABS };

struct item {
	enum kind kind;
	int percent, pages;
	int album;              /* in ALL: stands for this many pictures */
	const char *id, *path, *title;
};

static struct shelf_handler on;
static lv_obj_t *area, *name_img, *name_text;
static lv_group_t *group;

static char *raw;               /* the index file; items point into it */
static size_t raw_len;
static struct item *items;
static int nitems, busy;
static struct stat seen;
static pid_t indexer;
static int again;

static enum tab tab;
static int page, npages, per_page;
static struct item *shown;      /* what the tab holds, without the card */
static int nshown;
static struct item card;        /* path is NULL if there is none */

/* The focused item: @0..@3 for the tabs, @menu, or a file's path. It outlives
 * rebuilds, page turns and new indexes. */
static char focus[1024];
static int building;

/* ---- cover images ---- */

static struct image {
	char name[64];
	uint8_t *data;
	lv_image_dsc_t dsc;
	unsigned used;
} images[IMAGES];
static unsigned builds;

static const lv_image_dsc_t *image(const char *id, const char *what)
{
	char name[64], path[512];
	struct image *m = NULL;
	int w, h, max;
	size_t n;
	FILE *f;

	if (!strcmp(id, "-"))
		return NULL;
	snprintf(name, sizeof(name), "%s.%s.pgm", id, what);
	for (int i = 0; i < IMAGES; i++) {
		if (images[i].data && !strcmp(images[i].name, name)) {
			images[i].used = builds;
			return &images[i].dsc;
		}
		if (!m || images[i].used < m->used)
			m = &images[i];
	}
	if (m->data && m->used == builds)
		return NULL; /* never drop one that is on screen */
	snprintf(path, sizeof(path), "%s/%s", sys_path(CACHE), name);
	f = fopen(path, "rb");
	if (!f)
		return NULL;
	if (fscanf(f, "P5 %d %d %d", &w, &h, &max) != 3 || fgetc(f) == EOF ||
	    w < 1 || h < 1 || w > 2000 || h > 2000 || max != 255) {
		fclose(f);
		return NULL;
	}
	free(m->data);
	n = (size_t)w * h;
	m->data = malloc(n);
	if (m->data && fread(m->data, 1, n, f) != n) {
		free(m->data);
		m->data = NULL;
	}
	fclose(f);
	if (!m->data)
		return NULL;
	strcpy(m->name, name);
	m->used = builds;
	m->dsc = (lv_image_dsc_t){
		.header = { .magic = LV_IMAGE_HEADER_MAGIC,
			    .cf = LV_COLOR_FORMAT_L8,
			    .w = w, .h = h, .stride = w },
		.data_size = n, .data = m->data };
	return &m->dsc;
}

/* ---- the index ---- */

static char *field(char **p, char end)
{
	char *s = *p, *e = s ? strchr(s, end) : NULL;

	if (!e) {
		*p = NULL;
		return NULL;
	}
	*e = 0;
	*p = e + 1;
	return s;
}

static int parse(char *text)
{
	static const char *const kinds[] = { "book", "pdf", "comic",
					     "picture" };
	char *p = text, *line = field(&p, '\n');
	int max = 0;

	free(items);
	items = NULL;
	nitems = 0;
	if (!line || strncmp(line, "c69-shelf\t1\t", 12))
		return -1;
	busy = strcmp(line + 12, "done") != 0;
	for (char *c = p; *c; c++)
		max += *c == '\n';
	items = calloc(max + 1, sizeof(*items));
	if (!items)
		return -1;
	while ((line = field(&p, '\n'))) {
		struct item *t = &items[nitems];
		char *kind = field(&line, '\t'), *pc = field(&line, '\t');
		char *pages = field(&line, '\t'), *id = field(&line, '\t');
		char *path = field(&line, '\t');

		if (!path)
			continue;
		for (int k = 0; k < 4; k++)
			if (!strcmp(kind, kinds[k])) {
				t->kind = k;
				t->percent = atoi(pc);
				t->pages = atoi(pages);
				t->id = id;
				t->path = path;
				t->title = line;
				nitems++;
				break;
			}
	}
	return 0;
}

/* 1 if there is something new to show. */
static int load(void)
{
	char path[512], *text;
	struct stat st;
	FILE *f;
	size_t n;
	int was_busy = busy;

	snprintf(path, sizeof(path), "%s/index.tsv", sys_path(CACHE));
	f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fstat(fileno(f), &st) ||
	    (st.st_ino == seen.st_ino && st.st_size == seen.st_size &&
	     st.st_mtim.tv_sec == seen.st_mtim.tv_sec &&
	     st.st_mtim.tv_nsec == seen.st_mtim.tv_nsec) ||
	    !(text = malloc(2 * (st.st_size + 1)))) {
		fclose(f);
		return 0;
	}
	seen = st;
	n = fread(text, 1, st.st_size, f);
	fclose(f);
	text[n] = 0;
	/* The second half stays as read, to compare with next time. */
	memcpy(text + st.st_size + 1, text, n + 1);
	if (raw && nitems) {
		const char *old = raw + raw_len + 1;

		if (!strcmp(old + strcspn(old, "\n"),
			    text + strcspn(text, "\n"))) {
			free(text); /* the page still points into the old one */
			return 0;
		}
	}
	free(shown);
	shown = NULL;
	nshown = 0;
	card.path = NULL;
	free(raw);
	raw = text;
	raw_len = st.st_size;
	parse(text);
	return nitems || busy != was_busy;
}

static void start_indexer(void)
{
	sigset_t none;

	if (indexer) {
		again = 1;
		return;
	}
	again = 0;
	if (access(config.reader, X_OK))
		return;
	indexer = fork();
	if (indexer < 0)
		indexer = 0;
	if (indexer)
		return;
	prctl(PR_SET_PDEATHSIG, SIGTERM);
	signal(SIGPIPE, SIG_DFL);
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	if (nice(10) == -1) {
		/* not important */
	}
	setenv("C69_SHELF", sys_path(CACHE), 1);
	execl(config.reader, config.reader, "--index", (char *)NULL);
	_exit(127);
}

/* ---- what is on the shelf ---- */

static int in_tab(const struct item *t)
{
	switch (tab) {
	case BOOKS: return t->kind == BOOK || t->kind == COMIC;
	case PDFS: return t->kind == PDF;
	case PICTURES: return t->kind == PICTURE;
	default: return 1;
	}
}

static size_t folder_len(const char *path)
{
	return strrchr(path, '/') - path;
}

static int same_folder(const char *a, const char *b)
{
	size_t n = folder_len(a);

	return n == folder_len(b) && !strncmp(a, b, n);
}

static void select_items(void)
{
	free(shown);
	shown = calloc(nitems + 1, sizeof(*shown));
	nshown = 0;
	card.path = NULL;
	if (!shown)
		return;
	for (int i = 0; i < nitems; i++) {
		struct item *t = &items[i];

		if (!in_tab(t))
			continue;
		/* Opened ones come first, so the first is the latest. */
		if (!card.path && !nshown && t->percent >= 0 &&
		    t->kind != PICTURE) {
			card = *t;
			continue;
		}
		if (tab == ALL && t->kind == PICTURE) {
			int k = 0;

			/* One tile for each folder of pictures. */
			while (k < nshown && !(shown[k].album &&
					       same_folder(shown[k].path,
							   t->path)))
				k++;
			if (k < nshown) {
				shown[k].album++;
				continue;
			}
			shown[nshown] = *t;
			shown[nshown++].album = 1;
			continue;
		}
		shown[nshown++] = *t;
	}
}

static int find_shown(const char *path)
{
	for (int i = 0; i < nshown; i++)
		if (!strcmp(shown[i].path, path))
			return i;
	return -1;
}

/* ---- drawing ---- */

static void draw(void);

static void redraw(void *unused)
{
	(void)unused;
	if (!area)
		return; /* the page was left in the meantime */
	building = 1; /* the focus wanders while things disappear */
	lv_obj_clean(area);
	draw();
	app_new_screen();
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int border)
{
	lv_obj_t *o = lv_obj_create(parent);

	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_scrollable(o, false);
	lv_obj_set_clickable(o, false);
	lv_obj_set_style_border_width(o, border, 0);
	lv_obj_set_style_border_color(o, lv_color_black(), 0);
	return o;
}

static void fill(lv_obj_t *o, lv_color_t c)
{
	lv_obj_set_style_bg_color(o, c, 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, const char *s)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_obj_set_style_text_font(l, f, 0);
	lv_label_set_text(l, s);
	return l;
}

static void bar(lv_obj_t *parent, int x, int y, int w, int h, int percent)
{
	lv_obj_t *o = box(parent, x, y, w, h, 2), *in;

	if (percent > 0) {
		in = box(o, 0, 0, LV_MAX(2, (w - 4) * LV_MIN(percent, 100) / 100),
			 h - 4, 0);
		fill(in, lv_color_black());
	}
}

/* A focusable thing. When focused it gets a black frame around it. */
static void focusable(lv_obj_t *o, lv_event_cb_t focused, lv_event_cb_t clicked,
		      const void *arg)
{
	lv_obj_set_clickable(o, true);
	lv_obj_set_style_outline_color(o, lv_color_black(), 0);
	lv_obj_set_style_outline_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_outline_width(o, 6, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_pad(o, 3, LV_STATE_FOCUSED);
	lv_obj_add_event_cb(o, focused, LV_EVENT_FOCUSED, (void *)arg);
	lv_obj_add_event_cb(o, clicked, LV_EVENT_CLICKED, (void *)arg);
	lv_group_add_obj(group, o);
}

static void show_name(const struct item *t)
{
	const lv_image_dsc_t *d = NULL;
	char s[300];

	if (!name_img)
		return;
	if (t && !t->album)
		d = image(t->id, "name");
	lv_obj_set_hidden(name_img, !d);
	lv_obj_set_hidden(name_text, d || !t);
	if (d) {
		lv_image_set_src(name_img, d);
	} else if (t && t->album) {
		size_t n = folder_len(t->path);
		const char *f = memrchr(t->path, '/', n);

		f = f ? f + 1 : t->path;
		snprintf(s, sizeof(s), "%.*s, %d picture%s",
			 (int)(t->path + n - f), f, t->album,
			 t->album == 1 ? "" : "s");
		lv_label_set_text(name_text, s);
	} else if (t) {
		lv_label_set_text(name_text, t->title);
	}
}

static void item_focused(lv_event_t *e)
{
	const struct item *t = lv_event_get_user_data(e);

	if (building)
		return;
	snprintf(focus, sizeof(focus), "%s", t->path);
	/* The card says it all by itself. */
	show_name(t == &card ? NULL : t);
}

static void item_clicked(lv_event_t *e)
{
	const struct item *t = lv_event_get_user_data(e);
	char path[1024];

	snprintf(path, sizeof(path), "%s", t->path);
	snprintf(focus, sizeof(focus), "%s", path);
	if (t->album) {
		tab = PICTURES;
		lv_async_call(redraw, NULL);
		return;
	}
	/* The reader needs the processor more. It starts over afterwards. */
	if (indexer)
		kill(indexer, SIGTERM);
	on.open(path); /* may rebuild the page, t is gone after this */
}

static void control_focused(lv_event_t *e)
{
	if (building)
		return;
	snprintf(focus, sizeof(focus), "%s",
		 (const char *)lv_event_get_user_data(e));
	show_name(NULL);
}

static void tab_clicked(lv_event_t *e)
{
	const char *id = lv_event_get_user_data(e);

	snprintf(focus, sizeof(focus), "%s", id);
	tab = id[1] - '0';
	page = 0;
	lv_async_call(redraw, NULL);
}

static void menu_clicked(lv_event_t *e)
{
	(void)e;
	on.menu();
}

/* Moving past either end of a page turns it. */
static void turn(int by)
{
	int i = (page + by) * per_page;

	if (page + by < 0 || page + by >= npages)
		return;
	if (by < 0)
		i += per_page - 1;
	snprintf(focus, sizeof(focus), "%s",
		 shown[LV_MIN(i, nshown - 1)].path);
	lv_async_call(redraw, NULL);
}

static void edge_focused(lv_event_t *e)
{
	if (!building)
		turn((int)(intptr_t)lv_event_get_user_data(e));
}

static void next_clicked(lv_event_t *e)
{
	(void)e;
	if (page + 1 < npages) {
		turn(1);
	} else {
		snprintf(focus, sizeof(focus), "%s", shown[0].path);
		lv_async_call(redraw, NULL);
	}
}

static void edge(int by)
{
	lv_obj_t *o = box(area, 0, GRID_Y, 1, 1, 0);

	lv_obj_add_event_cb(o, edge_focused, LV_EVENT_FOCUSED,
			    (void *)(intptr_t)by);
	lv_group_add_obj(group, o);
}

static void draw_top(int w)
{
	static const char *const names[TABS] = { "All", "Books", "PDFs",
						 "Pictures" };
	static const char *const ids[TABS] = { "@0", "@1", "@2", "@3" };
	int x = PAD;
	lv_obj_t *o, *l;

	for (int i = 0; i < TABS; i++) {
		int tw;

		o = box(area, x, 8, 10, TOP_H, 2);
		l = text(o, &font_small, names[i]);
		lv_obj_update_layout(l);
		tw = lv_obj_get_width(l) + 40;
		lv_obj_set_width(o, tw);
		lv_obj_center(l);
		if (i == (int)tab) {
			fill(o, lv_color_black());
			lv_obj_set_style_text_color(o, lv_color_white(), 0);
		}
		focusable(o, control_focused, tab_clicked, ids[i]);
		x += tw - 2; /* neighbours share a line */
	}
	o = box(area, w - PAD - 126, 8, 126, TOP_H, 2);
	l = text(o, &font_small, "Menu");
	lv_obj_center(l);
	focusable(o, control_focused, menu_clicked, "@menu");
}

static lv_obj_t *cover(lv_obj_t *parent, const struct item *t, const char *what,
		       int w, int h)
{
	const lv_image_dsc_t *d = image(t->id, what);
	lv_obj_t *o, *l;

	if (d) {
		o = lv_image_create(parent);
		lv_image_set_src(o, d);
		return o;
	}
	/* Not drawn yet: the bare title until it is. */
	o = box(parent, 0, 0, w, h, 2);
	l = text(o, &font_small, t->title);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w - 24, h - 24);
	lv_obj_set_pos(l, 10, 10);
	return o;
}

static void draw_card(int w)
{
	lv_obj_t *o = box(area, PAD, CARD_Y, w - 2 * PAD, CARD_H, 2), *l;
	const lv_image_dsc_t *d;
	const int x = 234, right = w - 2 * PAD - 24;
	char s[64];

	focusable(o, item_focused, item_clicked, &card);
	/* The frame grows inwards, as there is no room for one around it. */
	lv_obj_set_style_outline_width(o, 6, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_pad(o, -2, LV_STATE_FOCUSED);
	l = cover(o, &card, "big", 190, 270);
	lv_obj_set_pos(l, 14, 14);
	l = text(o, &font_small,
		 card.percent >= 100 ? "Finished" : "Continue reading");
	lv_obj_set_pos(l, x, 14);
	d = image(card.id, "title");
	if (d) {
		l = lv_image_create(o);
		lv_image_set_src(l, d);
		lv_obj_set_pos(l, x, 46);
	} else {
		l = text(o, &font_body, card.title);
		lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_size(l, right - x, 150);
		lv_obj_set_pos(l, x, 52);
	}
	bar(o, x, 242, right - x, 12, card.percent);
	if (card.pages > 0) {
		snprintf(s, sizeof(s), "Page %d of %d",
			 LV_CLAMP(1, (card.percent * card.pages + 50) / 100,
				  card.pages), card.pages);
		l = text(o, &font_small, s);
		lv_obj_set_pos(l, x, 260);
	}
	snprintf(s, sizeof(s), "%d%%", LV_MIN(card.percent, 100));
	l = text(o, &font_small, s);
	lv_obj_align(l, LV_ALIGN_TOP_RIGHT, -22, 260);
}

static void draw_tile(const struct item *t, int x, int y)
{
	int h = TILE_H + (t->kind == PICTURE ? 0 : 8 + BAR_H);
	lv_obj_t *o = box(area, x, y, TILE_W, h, 0), *l;
	char s[32];

	cover(o, t, "cover", TILE_W, TILE_H);
	if (t->kind != PICTURE)
		bar(o, 0, TILE_H + 8, TILE_W, BAR_H, t->percent);
	if (t->album) {
		l = box(o, 0, TILE_H - 36, TILE_W, 36, 2);
		fill(l, lv_color_white());
		snprintf(s, sizeof(s), t->album > 999 ? "%d photos"
				       : t->album > 1 ? "%d pictures"
						      : "%d picture", t->album);
		lv_obj_center(text(l, &font_small, s));
	}
	focusable(o, item_focused, item_clicked, t);
}

static void draw_empty(int w)
{
	const char *s =
		access(config.reader, X_OK)
			? "The book reader is not installed yet."
		: busy || indexer ? "Looking for books..."
		: nitems ? "Nothing of this kind yet."
			 : "No books yet.\n\nCopy EPUB or PDF files, comics or "
			   "pictures to the Books folder, or put in an SD "
			   "card.";
	lv_obj_t *l = text(area, &font_body, s);

	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, w - 4 * PAD);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_line_space(l, 8, 0);
	lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 300);
}

static void draw(void)
{
	int w, top, at, gap, want, was_empty = !focus[0];
	char s[32];
	lv_obj_t *o;

	builds++;
	building = 1;
	lv_obj_update_layout(area);
	w = lv_obj_get_width(area);
	select_items();
	name_img = lv_image_create(area);
	lv_obj_set_pos(name_img, PAD, NAME_Y);
	name_text = text(area, &font_small, "");
	lv_label_set_long_mode(name_text, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(name_text, w - 2 * PAD - 110,
			lv_font_get_line_height(&font_small));
	lv_obj_set_pos(name_text, PAD, NAME_Y + 3);
	show_name(NULL);

	draw_top(w);
	if (card.path)
		draw_card(w);
	top = card.path ? GRID_Y : CARD_Y + 8;
	per_page = COLS * (card.path ? 2 : 3);
	npages = (nshown + per_page - 1) / per_page;
	at = find_shown(focus);
	page = at >= 0 ? at / per_page : LV_CLAMP(0, page, LV_MAX(npages - 1, 0));
	gap = (w - 2 * PAD - COLS * TILE_W) / (COLS - 1);
	if (page > 0)
		edge(-1);
	for (int i = page * per_page; i < nshown && i < (page + 1) * per_page;
	     i++) {
		int k = i - page * per_page;

		draw_tile(&shown[i], PAD + k % COLS * (TILE_W + gap),
			  top + k / COLS * ROW_H);
	}
	if (page + 1 < npages)
		edge(1);
	if (!card.path && !nshown)
		draw_empty(w);
	if (npages > 1) {
		/* On a white box, so that a long name ends before it. */
		o = box(area, w - PAD - 110, NAME_Y - 4, 110, 42, 0);
		fill(o, lv_color_white());
		snprintf(s, sizeof(s), "%d of %d", page + 1, npages);
		lv_obj_align(text(o, &font_small, s), LV_ALIGN_RIGHT_MID, 0, 0);
		lv_obj_set_clickable(o, true);
		lv_obj_add_event_cb(o, next_clicked, LV_EVENT_CLICKED, NULL);
	}

	/* Objects in the group: tabs, menu, card, edge, tiles, edge. */
	if (focus[0] == '@')
		want = focus[1] == 'm' ? TABS : focus[1] - '0';
	else if (at >= 0)
		want = TABS + 1 + !!card.path + (page > 0) + at % per_page;
	else if (card.path || nshown)
		want = TABS + 1 + (!card.path && page > 0);
	else
		want = 0;
	building = 0;
	o = lv_group_get_obj_by_index(group, want);
	if (lv_group_get_focused(group) == o)
		lv_obj_send_event(o, LV_EVENT_FOCUSED, NULL);
	else
		lv_group_focus_obj(o);
	/* Nothing chosen this yet: start on the books once there are some. */
	if (was_empty && !want)
		focus[0] = 0;
}

static void area_gone(lv_event_t *e)
{
	if (lv_event_get_target(e) == area)
		area = name_img = name_text = NULL;
}

/* ---- the outside ---- */

void shelf_init(const struct shelf_handler *h)
{
	on = *h;
	load();
	start_indexer();
}

void shelf_build(lv_obj_t *a, lv_group_t *g)
{
	area = a;
	group = g;
	lv_obj_add_event_cb(a, area_gone, LV_EVENT_DELETE, NULL);
	draw();
}

void shelf_refresh(void)
{
	start_indexer();
}

int shelf_poll(void)
{
	int st, ended = 0;

	if (indexer && waitpid(indexer, &st, WNOHANG) == indexer) {
		indexer = 0;
		ended = 1;
		if (again)
			start_indexer();
	}
	return load() || (ended && !nitems);
}
