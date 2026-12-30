// SPDX-License-Identifier: GPL-2.0-only
/*
 * The screens. Each one is rebuilt from scratch whenever something changes;
 * the display daemon only drives pixels that differ, so that costs nothing on
 * the panel and leaves no state to keep in step.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "bt.h"
#include "files.h"
#include "shelf.h"
#include "sys.h"
#include "ui.h"
#include "wifi.h"

LV_FONT_DECLARE(font_small)
LV_FONT_DECLARE(font_body)
LV_FONT_DECLARE(font_title)
LV_FONT_DECLARE(font_value)

#define I_WIFI "\xef\x87\xab"
#define I_SD "\xef\x9f\x82"
#define I_DISK "\xef\x82\xa0"
#define I_BOOK "\xef\x80\xad"
#define I_COG "\xef\x80\x93"
#define I_POWER "\xef\x80\x91"
#define I_LOCK "\xef\x80\xa3"
#define I_CHECK "\xef\x80\x8c"
#define I_REDO "\xef\x80\x9e"
#define I_CLOCK "\xef\x80\x97"
#define I_INFO "\xef\x81\x9a"
#define I_LEFT "\xef\x81\x93"
#define I_ERASER "\xef\x84\xad"
#define I_BOLT "\xef\x83\xa7"
#define I_TEMP "\xef\x8b\x89"
#define I_CROSS "\xef\x80\x8d"
#define I_DELETE "\xef\x95\x9a"
#define I_CHIP "\xef\x8b\x9b"
#define I_CONTRAST "\xef\x81\x82"
#define I_BT "\xef\x8a\x93"
#define I_FOLDER "\xef\x81\xbb"
#define I_FILE "\xef\x85\x9b"
#define I_TEXT "\xef\x85\x9c"
#define I_IMAGE "\xef\x80\xbe"
#define I_GLOBE "\xef\x82\xac"
#define I_KEYBOARD "\xef\x84\x9c"
#define I_HEADPHONES "\xef\x80\xa5"
#define I_GAMEPAD "\xef\x84\x9b"
#define I_MOUSE "\xef\xa3\x8c"
#define I_PHONE "\xef\x8f\x8d"
#define I_COMPUTER "\xef\x84\x88"
#define I_TRASH "\xef\x87\xb8"
#define I_COPY "\xef\x83\x85"
#define I_CUT "\xef\x83\x84"
#define I_PASTE "\xef\x83\xaa"
#define I_PLUS "\xef\x81\xa7"
#define I_PEN "\xef\x8c\x84"
#define I_EYE "\xef\x81\xae"

#define PAD 36
#define STATUS_H 56
#define HINT_H 52
#define MAX_NETS 24
#define MAX_BT 24
#define FILES_PER_PAGE 40

enum page { P_HOME, P_MENU, P_WIFI, P_NET, P_TYPE, P_FILES, P_FILE, P_DELETE,
	    P_BT, P_BT_DEVICE, P_BT_ASK, P_STORAGE, P_BATTERY, P_SETTINGS,
	    P_ZONE, P_ABOUT, P_POWER, P_CONFIRM, P_BUSY };

static enum page page;
static lv_group_t *group;
static lv_obj_t *list, *hint, *keyboard, *typed_label;
static lv_style_t st_row, st_row_on, st_key, st_key_on;
static lv_timer_t *notice_timer;
static char notice[96];

/* Which row is focused, by name, so it survives a rebuild. */
static char focus_id[64], menu_focus[64];

static struct wifi_net nets[MAX_NETS], chosen;
static int nnets;
static int key_set; /* letters, capitals, symbols */

/* What the keyboard page is asking for. */
static struct {
	const char *title, *label;
	char about[256], text[128];
	void (*done)(const char *text);
	enum page from;
} typing;

/* Files: "" is the list of places to look. */
static char dir[1024], chosen_path[1280], held_path[1280];
static struct entry *entries;
static int nentries, first_entry, held_move;

static struct bt_device bt_list[MAX_BT], bt_chosen;
static enum page asked_from;
static struct volume vols[4];
static enum { TURN_OFF, RESTART, TO_ANDROID } power_way; /* to confirm */

static void go(enum page p);
static void rebuild(void);
static const char *file_id(const char *name);
static const char *base_name(const char *path);

typedef void (*row_fn)(void *arg);
struct row { row_fn fn; void *arg; char id[64]; };
static struct row rows[64];
static int nrows;

/* ---- pieces ---- */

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

static void on_focus(lv_event_t *e)
{
	struct row *r = lv_event_get_user_data(e);

	snprintf(focus_id, sizeof(focus_id), "%s", r->id);
	lv_obj_scroll_to_view(lv_event_get_target(e), LV_ANIM_OFF);
}

static void on_click(lv_event_t *e)
{
	struct row *r = lv_event_get_user_data(e);
	struct row copy = *r; /* fn usually rebuilds the page */

	copy.fn(copy.arg);
}

/* A full-width row: icon, title, a second line, and something on the right.
 * Rows without fn are plain information and cannot be focused. */
static void row(const char *id, const char *icon, const char *title,
		const char *sub, const char *right, row_fn fn, void *arg)
{
	lv_obj_t *o, *l;
	int w = lv_obj_get_width(list), h = sub ? 104 : 78, rw = 0;

	if (nrows == (int)(sizeof(rows) / sizeof(rows[0])))
		return;
	o = lv_obj_create(list);
	lv_obj_remove_style_all(o);
	lv_obj_add_style(o, &st_row, 0);
	lv_obj_set_size(o, w, h);
	lv_obj_set_scrollable(o, false);
	lv_obj_set_scroll_on_focus(o, false);
	if (icon) {
		l = text(o, &font_title, icon);
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 16, 0);
	}
	if (right) {
		l = text(o, &font_value, right);
		lv_obj_update_layout(l);
		if (lv_obj_get_width(l) > w / 2) {
			lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
			lv_obj_set_size(l, w / 2,
					lv_font_get_line_height(&font_value));
			lv_obj_update_layout(l);
		}
		lv_obj_align(l, LV_ALIGN_RIGHT_MID, -16, 0);
		rw = lv_obj_get_width(l) + 32;
	}
	l = text(o, &font_body, title);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w - 92 - 16 - rw, lv_font_get_line_height(&font_body));
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 92, sub ? -19 : 0);
	if (sub) {
		l = text(o, &font_small, sub);
		lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_size(l, w - 92 - 16 - rw,
				lv_font_get_line_height(&font_small));
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 92, 22);
	}
	if (!fn) {
		lv_obj_set_clickable(o, false);
		return;
	}
	rows[nrows] = (struct row){ .fn = fn, .arg = arg };
	snprintf(rows[nrows].id, sizeof(rows[nrows].id), "%s", id);
	lv_obj_add_style(o, &st_row_on, LV_STATE_FOCUSED);
	lv_obj_add_event_cb(o, on_focus, LV_EVENT_FOCUSED, &rows[nrows]);
	lv_obj_add_event_cb(o, on_click, LV_EVENT_CLICKED, &rows[nrows]);
	lv_group_add_obj(group, o);
	nrows++;
}

static void note(const char *fmt, ...)
{
	char s[400];
	va_list ap;
	lv_obj_t *l;

	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	l = text(list, &font_small, s);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, lv_obj_get_width(list));
	lv_obj_set_style_pad_all(l, 16, 0);
	lv_obj_set_style_text_line_space(l, 6, 0);
}

static void meter(int percent)
{
	int w = lv_obj_get_width(list) - 32;
	lv_obj_t *hold = box(list, 0, 0, lv_obj_get_width(list), 52), *o;

	o = box(hold, 16, 8, w, 30);
	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_border_color(o, lv_color_black(), 0);
	percent = LV_CLAMP(0, percent, 100);
	if (percent)
		line(hold, 22, 14, LV_MAX(2, (w - 12) * percent / 100), 18);
}

/* ---- text helpers ---- */

static void clock_text(char *s, size_t n)
{
	time_t t = time(NULL);

	strftime(s, n, config.clock_24h ? "%H:%M" : "%I:%M", localtime(&t));
	if (s[0] == '0' && !config.clock_24h)
		memmove(s, s + 1, strlen(s));
}

static int clock_is_set(void)
{
	return time(NULL) > 1700000000;
}

static const char *signal_text(int dbm)
{
	return dbm >= -55 ? "Strong" : dbm >= -70 ? "Good" : "Weak";
}

static const char *band(int freq)
{
	return freq >= 5925 ? "6 GHz" : freq >= 4900 ? "5 GHz" : "2.4 GHz";
}

static void zone_text(int m, char *s, size_t n)
{
	int a = m < 0 ? -m : m;

	if (!m)
		snprintf(s, n, "UTC");
	else
		snprintf(s, n, "UTC%c%d:%02d", m < 0 ? '-' : '+', a / 60,
			 a % 60);
}

static void hint_default(void)
{
	if (notice[0])
		lv_label_set_text(hint, notice);
	else if (page == P_TYPE)
		lv_label_set_text(hint, "Page keys: move    Hold: up or down    "
					"Centre: type");
	else if (page == P_HOME)
		lv_label_set_text(hint, "Page keys: move    Centre: open    "
					"Hold centre: menu");
	else
		lv_label_set_text(hint, "Page keys: move    Centre: open    "
					"Hold centre: back");
}

static void notice_over(lv_timer_t *t)
{
	lv_timer_pause(t);
	notice[0] = 0;
	hint_default();
}

static void say(const char *s)
{
	snprintf(notice, sizeof(notice), "%s", s);
	lv_timer_reset(notice_timer);
	lv_timer_resume(notice_timer);
	hint_default();
}

/* ---- actions ---- */

static void act_go(void *arg) { go((enum page)(intptr_t)arg); }
#define GO(p) act_go, (void *)(intptr_t)(p)

static enum page parent_of(enum page p)
{
	switch (p) {
	case P_NET: return P_WIFI;
	case P_TYPE: return typing.from;
	case P_FILE: return P_FILES;
	case P_DELETE: return P_FILE;
	case P_BT_DEVICE: return P_BT;
	case P_BT_ASK: return asked_from;
	case P_ZONE:
	case P_ABOUT: return P_SETTINGS;
	case P_CONFIRM: return P_POWER;
	case P_MENU: return P_HOME;
	default: return P_MENU;
	}
}

static void back_row(void)
{
	row("back", I_LEFT, "Back", NULL, NULL, GO(parent_of(page)));
}

static enum page opened_from;

/* path may be NULL for the app's own first screen. */
static void open_with(enum app a, const char *path)
{
	char copy[1280];

	snprintf(copy, sizeof(copy), "%s", path ? path : "");
	if (app_start(a, path ? copy : NULL)) {
		say(a == APP_BROWSER ? "The web browser is not installed yet"
				     : "The book reader is not installed yet");
		return;
	}
	opened_from = page;
	go(P_BUSY);
}

static void act_browser(void *arg) { (void)arg; open_with(APP_BROWSER, NULL); }
static void shelf_open(const char *path) { open_with(APP_READER, path); }
static void shelf_menu(void) { go(P_MENU); }

void ui_app_closed(enum app a, int status)
{
	int browser = a == APP_BROWSER;

	go(opened_from);
	if (!browser)
		shelf_refresh();
	if (status == 127 || status == 126)
		say(browser ? "The web browser could not be started"
			    : "The book reader could not be started");
	else if (status)
		say(browser ? "The web browser stopped unexpectedly"
			    : "The book reader stopped unexpectedly");
}

static void start_connect(const char *p)
{
	char s[96];

	if (wifi_connect(&chosen, p)) {
		say("Could not start connecting");
		return;
	}
	go(P_WIFI);
	snprintf(s, sizeof(s), "Connecting to %.60s...", chosen.name);
	say(s);
}

static void start_typing(const char *title, const char *label,
			 const char *about, const char *start,
			 void (*done)(const char *))
{
	typing.title = title;
	typing.label = label;
	typing.done = done;
	typing.from = page;
	snprintf(typing.about, sizeof(typing.about), "%s", about);
	snprintf(typing.text, sizeof(typing.text), "%s", start);
	key_set = 0;
	go(P_TYPE);
}

static void password_typed(const char *p)
{
	if (strlen(p) < 8)
		say("Wi-Fi passwords have at least 8 characters");
	else if (strlen(p) > 63)
		say("Wi-Fi passwords have at most 63 characters");
	else
		start_connect(p);
}

static void ask_password(void)
{
	start_typing("Wi-Fi password", "Password for", chosen.name, "",
		     password_typed);
	typing.from = P_WIFI;
}

static void act_net(void *arg)
{
	chosen = *(struct wifi_net *)arg;
	if (chosen.saved_id >= 0) {
		go(P_NET);
	} else if (chosen.sec == SEC_UNSUPPORTED) {
		say("This kind of network is not supported yet");
	} else if (chosen.sec == SEC_OPEN) {
		start_connect(NULL);
	} else {
		ask_password();
	}
}

static void act_join_saved(void *arg) { (void)arg; start_connect(NULL); }

static void act_new_pass(void *arg)
{
	(void)arg;
	ask_password();
}

static void act_forget(void *arg)
{
	int bad = wifi_forget(chosen.saved_id);

	(void)arg;
	go(P_WIFI);
	say(bad ? "Could not forget the network" : "Network forgotten");
}

static void act_scan(void *arg)
{
	(void)arg;
	say(wifi_scan() ? "Could not search, try again shortly"
			: "Searching...");
}

static void act_disconnect(void *arg)
{
	(void)arg;
	say(wifi_disconnect() ? "Could not disconnect" : "Disconnected");
	rebuild();
}

static void act_reconnect(void *arg)
{
	(void)arg;
	say(wifi_reconnect() ? "Could not reconnect" : "Reconnecting...");
}

static void act_volume(void *arg)
{
	struct volume *v = arg;

	if (v->mount[0])
		say(sys_unmount(v) ? "The card is in use, close its files first"
				   : "You can take the card out now");
	else
		say(sys_mount(v) ? "Could not read this card"
				 : "The card is ready");
	shelf_refresh();
	rebuild();
}

static void saved_settings(void)
{
	if (config_save())
		say("Could not save the settings");
	rebuild();
}

static void act_24h(void *arg)
{
	(void)arg;
	config.clock_24h = !config.clock_24h;
	saved_settings();
}

static void act_ghost(void *arg)
{
	static const int steps[] = { 1, 4, 8, 16, 0 };
	int i = 0;

	(void)arg;
	while (i < 5 && steps[i] != config.full_every)
		i++;
	config.full_every = steps[(i + 1) % 5];
	saved_settings();
}

static void act_clean(void *arg) { (void)arg; app_clean_screen(); }

static void act_wifi_ps(void *arg)
{
	if (wifi_set_power_save(!(intptr_t)arg))
		say("Could not change it");
	rebuild();
}

static void act_zone(void *arg)
{
	config.utc_offset_min = (int)(intptr_t)arg;
	config_apply_timezone();
	go(P_SETTINGS);
	saved_settings();
}

static void act_confirm(void *arg)
{
	power_way = (intptr_t)arg;
	go(P_CONFIRM);
}

static void act_power_now(void *arg)
{
	static const struct {
		const char *title, *text, *failed, *command[3];
	} ways[] = {
		[TURN_OFF] = { "Powered off", "Hold the power button to start",
			       "That did not work", { "poweroff" } },
		[RESTART] = { "Restarting", "This takes about 15 seconds",
			      "That did not work", { "reboot" } },
		[TO_ANDROID] = { "Starting Android", "This can take a minute",
				 "Android could not be started",
				 { BOOT_TOOL, "android" } },
	};
	lv_obj_t *scr = lv_screen_active(), *l;

	(void)arg;
	lv_group_remove_all_objs(group);
	lv_obj_clean(scr);
	list = NULL;
	l = text(scr, &font_title, ways[power_way].title);
	lv_obj_align(l, LV_ALIGN_CENTER, 0, -30);
	l = text(scr, &font_small, ways[power_way].text);
	lv_obj_align(l, LV_ALIGN_CENTER, 0, 30);
	app_clean_screen();
	app_finish_drawing();
	if (sys_run(ways[power_way].command)) {
		go(P_POWER);
		say(ways[power_way].failed);
		return;
	}
	page = P_BUSY; /* the system is stopping: leave the picture alone */
}

/* ---- on-screen keyboard ---- */

#define K_SHIFT "ABC"
#define K_SMALL "abc"
#define K_SYM "#+"
#define K_SPACE "Space"
#define K_DONE "Done"
#define LAST_ROWS "\n", K_SPACE, I_DELETE, I_CROSS, K_DONE, ""

static const char *const keys_small[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
	"a", "s", "d", "f", "g", "h", "j", "k", "l", "-", "\n",
	"z", "x", "c", "v", "b", "n", "m", ".", K_SHIFT, K_SYM, LAST_ROWS };
static const char *const keys_caps[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
	"A", "S", "D", "F", "G", "H", "J", "K", "L", "_", "\n",
	"Z", "X", "C", "V", "B", "N", "M", ".", K_SMALL, K_SYM, LAST_ROWS };
static const char *const keys_sym[] = {
	"!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
	"-", "_", "=", "+", "[", "]", "{", "}", "\\", "|", "\n",
	";", ":", "'", "\"", ",", ".", "<", ">", "/", "?", "\n",
	"`", "~", K_SMALL, K_SHIFT, LAST_ROWS };

static void show_typed(void)
{
	lv_label_set_text_fmt(typed_label, "%s_", typing.text);
}

static void key_pressed(lv_event_t *e)
{
	lv_obj_t *kb = lv_event_get_target(e);
	uint32_t sel = lv_buttonmatrix_get_selected_button(kb);
	const char *k = sel == LV_BUTTONMATRIX_BUTTON_NONE
				? NULL : lv_buttonmatrix_get_button_text(kb, sel);
	char *t = typing.text;
	size_t n = strlen(t);

	if (!k)
		return;
	if (!strcmp(k, K_SHIFT) || !strcmp(k, K_SMALL) || !strcmp(k, K_SYM)) {
		key_set = !strcmp(k, K_SHIFT) ? 1 : !strcmp(k, K_SYM) ? 2 : 0;
		lv_buttonmatrix_set_map(kb, key_set == 1   ? keys_caps
					    : key_set == 2 ? keys_sym
							   : keys_small);
	} else if (!strcmp(k, I_DELETE)) {
		/* A whole character: names can hold accented letters. */
		while (n && ((unsigned char)t[--n] & 0xc0) == 0x80)
			;
		t[n] = 0;
		show_typed();
	} else if (!strcmp(k, I_CROSS)) {
		go(typing.from);
	} else if (!strcmp(k, K_DONE)) {
		char copy[sizeof(typing.text)];

		strcpy(copy, t);
		typing.done(copy);
	} else if (n < sizeof(typing.text) - 1) {
		t[n] = !strcmp(k, K_SPACE) ? ' ' : k[0];
		t[n + 1] = 0;
		show_typed();
	}
}

static void build_type(void)
{
	lv_obj_t *scr = lv_screen_active(), *o;
	int w = lv_obj_get_width(scr);

	lv_obj_set_hidden(list, true);
	o = text(scr, &font_small, typing.label);
	lv_obj_set_pos(o, PAD, STATUS_H + 118);
	o = text(scr, &font_body, typing.about);
	lv_label_set_long_mode(o, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(o, w - 2 * PAD, lv_font_get_line_height(&font_body));
	lv_obj_set_pos(o, PAD, STATUS_H + 152);

	o = box(scr, PAD, STATUS_H + 220, w - 2 * PAD, 150);
	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_pad_all(o, 14, 0);
	typed_label = text(o, &font_body, "");
	lv_label_set_long_mode(typed_label, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(typed_label, LV_PCT(100));
	show_typed();

	keyboard = lv_buttonmatrix_create(scr);
	lv_obj_remove_style_all(keyboard);
	lv_buttonmatrix_set_map(keyboard, key_set == 1   ? keys_caps
					  : key_set == 2 ? keys_sym
							 : keys_small);
	lv_obj_set_pos(keyboard, 12, STATUS_H + 400);
	lv_obj_set_size(keyboard, w - 24, 480);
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

/* ---- pages ---- */

static void build_home(void)
{
	lv_obj_t *scr = lv_screen_active();

	lv_obj_set_hidden(list, true);
	shelf_build(box(scr, 0, STATUS_H, lv_obj_get_width(scr),
			lv_obj_get_height(scr) - STATUS_H - HINT_H), group);
}

static void build_menu(void)
{
	const struct bt_status *bt = bt_status();
	struct wifi_status w;
	struct battery b;
	char s[64];

	row("back", I_BOOK, "Library", NULL, NULL, GO(P_HOME));
	row("files", I_FOLDER, "Files", NULL, NULL, GO(P_FILES));
	row("browser", I_GLOBE, "Web browser", NULL, NULL, act_browser, NULL);
	wifi_status(&w);
	row("wifi", I_WIFI, "Wi-Fi", NULL,
	    !w.available    ? "Not available"
	    : w.connected   ? w.name
	    : w.connecting  ? "Connecting..."
			    : "Not connected", GO(P_WIFI));
	snprintf(s, sizeof(s), "%s", !bt->available ? "Not available"
				     : bt->powered  ? "On" : "Off");
	if (bt->powered && bt_devices(bt_list, 1) && bt_list[0].connected)
		snprintf(s, sizeof(s), "%s", bt_list[0].name);
	row("bt", I_BT, "Bluetooth", NULL, s, GO(P_BT));

	sys_volumes(vols, 1);
	sys_human(vols[0].free, s, sizeof(s) - 5);
	strcat(s, " free");
	row("storage", I_DISK, "Storage", NULL, s, GO(P_STORAGE));

	sys_battery(&b);
	if (b.percent < 0)
		snprintf(s, sizeof(s), "Unknown");
	else
		snprintf(s, sizeof(s), "%d%%%s", b.percent,
			 b.charging ? ", charging" : "");
	row("battery", I_BOLT, "Battery", NULL, s, GO(P_BATTERY));
	row("settings", I_COG, "Settings", NULL, NULL, GO(P_SETTINGS));
	row("power", I_POWER, "Restart or turn off", NULL, NULL, GO(P_POWER));
}

/* ---- files ---- */

static const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash && slash[1] ? slash + 1 : path;
}

enum kind { K_OTHER, K_BOOK, K_TEXT, K_PICTURE, K_PAGE };

static enum kind kind_of(const char *name)
{
	static const struct { const char *ext; enum kind kind; } known[] = {
		{ "epub", K_BOOK }, { "pdf", K_BOOK }, { "djvu", K_BOOK },
		{ "djv", K_BOOK }, { "cbz", K_BOOK }, { "cbr", K_BOOK },
		{ "cbt", K_BOOK }, { "fb2", K_BOOK }, { "mobi", K_BOOK },
		{ "azw", K_BOOK }, { "azw3", K_BOOK }, { "prc", K_BOOK },
		{ "chm", K_BOOK }, { "xps", K_BOOK }, { "rtf", K_BOOK },
		{ "doc", K_BOOK }, { "docx", K_BOOK }, { "odt", K_BOOK },
		{ "txt", K_TEXT }, { "md", K_TEXT }, { "log", K_TEXT },
		{ "jpg", K_PICTURE }, { "jpeg", K_PICTURE },
		{ "png", K_PICTURE }, { "gif", K_PICTURE },
		{ "webp", K_PICTURE }, { "bmp", K_PICTURE },
		{ "svg", K_PICTURE }, { "tif", K_PICTURE },
		{ "tiff", K_PICTURE },
		{ "html", K_PAGE }, { "htm", K_PAGE }, { "xhtml", K_PAGE } };
	const char *dot = strrchr(name, '.');
	size_t n = strlen(name);

	if (n > 8 && !strcasecmp(name + n - 8, ".fb2.zip"))
		return K_BOOK;
	for (size_t i = 0; dot && i < sizeof(known) / sizeof(known[0]); i++)
		if (!strcasecmp(dot + 1, known[i].ext))
			return known[i].kind;
	return K_OTHER;
}

static const char *kind_icon(const struct entry *e)
{
	static const char *const icons[] = { I_FILE, I_BOOK, I_TEXT, I_IMAGE,
					     I_GLOBE };

	return e->dir ? I_FOLDER : icons[kind_of(e->name)];
}

/* A row name that also tells long file names apart. */
static const char *file_id(const char *name)
{
	static char id[24];
	unsigned h = 5381;

	while (*name)
		h = h * 33 + (unsigned char)*name++;
	snprintf(id, sizeof(id), "file%08x", h);
	return id;
}

static const char *why(int e)
{
	switch (e) {
	case EEXIST:
	case ENOTEMPTY: return "There is already something with that name";
	case ENOSPC: return "There is not enough free space";
	case EPERM:
	case EACCES: return "This folder can only be looked at";
	case EROFS: return "The card is write protected";
	case EINVAL: return "That does not work with this name or folder";
	case ENOENT: return "It is not there any more";
	case EFBIG: return "The file is too big for this card";
	case EINTR: return "Stopped";
	case EBUSY: return "Something else is still being copied";
	default: return "That did not work";
	}
}

static void show_dir(const char *path, const char *focus)
{
	char copy[sizeof(dir)];

	snprintf(copy, sizeof(copy), "%s", path);
	strcpy(dir, copy);
	first_entry = 0;
	if (focus && dir[0]) {
		int n = files_list(dir, &entries);

		for (int i = 0; i < n; i++)
			if (!strcmp(entries[i].name, focus))
				first_entry = i - i % FILES_PER_PAGE;
		free(entries);
		entries = NULL;
	}
	go(P_FILES);
	if (focus) {
		strcpy(focus_id, file_id(focus));
		rebuild();
	}
}

static int is_place(const char *path)
{
	return !strcmp(path, config.home) || !strcmp(path, SD_MOUNT) ||
	       !strcmp(path, "/");
}

static void dir_up(void)
{
	char up[sizeof(dir)], name[256];

	if (is_place(dir)) {
		show_dir("", NULL);
		return;
	}
	snprintf(up, sizeof(up), "%s", dir);
	snprintf(name, sizeof(name), "%s", base_name(dir));
	*strrchr(up, '/') = 0;
	show_dir(up[0] ? up : "/", name);
}

static void act_up(void *arg) { (void)arg; dir_up(); }
static void act_place(void *arg) { show_dir(arg, NULL); }

static void act_entry(void *arg)
{
	struct entry *e = arg;
	int is_dir = e->dir;

	if (snprintf(chosen_path, sizeof(chosen_path), "%s/%s",
		     !strcmp(dir, "/") ? "" : dir, e->name) >=
	    (int)(is_dir ? sizeof(dir) : sizeof(chosen_path))) {
		say("This folder is too deep to open");
		return;
	}
	if (is_dir)
		show_dir(chosen_path, NULL);
	else
		go(P_FILE);
}

static void act_more(void *arg)
{
	first_entry += (int)(intptr_t)arg;
	go(P_FILES);
}

static void act_folder(void *arg)
{
	(void)arg;
	strcpy(chosen_path, dir);
	go(P_FILE);
}

static void folder_typed(const char *name)
{
	char copy[128];

	snprintf(copy, sizeof(copy), "%s", name);
	if (files_new_folder(dir, copy))
		say(why(errno));
	else
		show_dir(dir, copy);
}

static void act_new_folder(void *arg)
{
	(void)arg;
	start_typing("New folder", "In", base_name(dir), "", folder_typed);
}

static void job_started(int failed)
{
	int e = errno;

	if (failed)
		say(why(e));
	else
		rebuild();
}

static void act_paste(void *arg)
{
	int bad;

	(void)arg;
	bad = files_start(held_move ? JOB_MOVE : JOB_COPY, held_path, dir);
	if (!bad)
		held_path[0] = 0;
	job_started(bad);
}

static void act_drop(void *arg)
{
	(void)arg;
	held_path[0] = 0;
	rebuild();
}

static void act_stop(void *arg) { (void)arg; files_cancel(); }

static void job_row(void)
{
	static const char *const what[] = { "", "Copying", "Moving",
					    "Deleting" };
	int percent;
	enum files_job job = files_running(&percent);
	char s[32];

	if (!job)
		return;
	snprintf(s, sizeof(s), "%d%%", percent);
	row("stop", I_CROSS, what[job], "Choose this to stop",
	    job == JOB_DELETE ? NULL : s, act_stop, NULL);
}

static void build_places(void)
{
	int n = sys_volumes(vols, 4);
	char s[80], f[32];

	back_row();
	job_row();
	sys_human(vols[0].free, f, sizeof(f));
	snprintf(s, sizeof(s), "%s free", f);
	row("home", I_FOLDER, "My files", "On the reader", s, act_place,
	    config.home);
	for (int i = 1; i < n; i++) {
		if (strcmp(vols[i].mount, SD_MOUNT)) {
			if (!vols[i].mount[0])
				row(vols[i].device, I_SD, "Use the SD card",
				    NULL, NULL, act_volume, &vols[i]);
			continue;
		}
		sys_human(vols[i].free, f, sizeof(f));
		snprintf(s, sizeof(s), "%s free", f);
		row("sd", I_SD, "SD card", NULL, s, act_place, SD_MOUNT);
	}
	row("system", I_CHIP, "System files", "Can only be looked at", NULL,
	    act_place, "/");
	if (n == 1 && !vols[0].with_system)
		note("No SD card. Put one in and it shows up here.");
}

static void build_files(void)
{
	char s[320], size[32];
	int can;

	free(entries);
	entries = NULL;
	nentries = 0;
	if (!dir[0]) {
		build_places();
		return;
	}
	nentries = files_list(dir, &entries);
	if (nentries < 0) {
		int e = errno;

		nentries = 0;
		row("up", I_LEFT, "Back", NULL, NULL, act_up, NULL);
		note(e == EACCES ? "This folder cannot be opened."
				 : "This folder is not there any more.");
		return;
	}
	can = files_can_change(dir);
	row("up", I_LEFT, "Back", NULL, NULL, act_up, NULL);
	job_row();
	if (held_path[0] && can) {
		snprintf(s, sizeof(s), "%s \xe2\x80\x9c%s\xe2\x80\x9d here",
			 held_move ? "Move" : "Copy", base_name(held_path));
		row("paste", I_PASTE, s, NULL, NULL, act_paste, NULL);
		row("drop", I_CROSS, "Cancel", NULL, NULL, act_drop, NULL);
	}
	if (first_entry >= nentries)
		first_entry = 0;
	if (first_entry)
		row("less", I_LEFT, "Earlier files", NULL, NULL, act_more,
		    (void *)(intptr_t)-FILES_PER_PAGE);
	for (int i = first_entry;
	     i < nentries && i < first_entry + FILES_PER_PAGE; i++) {
		sys_human(entries[i].size, size, sizeof(size));
		row(file_id(entries[i].name), kind_icon(&entries[i]),
		    entries[i].name, NULL, entries[i].dir ? NULL : size,
		    act_entry, &entries[i]);
	}
	if (first_entry + FILES_PER_PAGE < nentries) {
		snprintf(s, sizeof(s), "%d more",
			 nentries - first_entry - FILES_PER_PAGE);
		row("more", I_REDO, "Later files", NULL, s, act_more,
		    (void *)(intptr_t)FILES_PER_PAGE);
	}
	if (!nentries)
		note("This folder is empty.");
	if (can) {
		row("new", I_PLUS, "New folder", NULL, NULL, act_new_folder,
		    NULL);
		if (!is_place(dir))
			row("this", I_COG, "Change this folder",
			    "Rename, copy, move or delete it", NULL,
			    act_folder, NULL);
	}
}

static const char *files_title(void)
{
	return !dir[0]			    ? "Files"
	       : !strcmp(dir, config.home)  ? "My files"
	       : !strcmp(dir, SD_MOUNT)	    ? "SD card"
	       : !strcmp(dir, "/")	    ? "System files"
					    : base_name(dir);
}

static void act_open_file(void *arg)
{
	open_with((enum app)(intptr_t)arg, chosen_path);
}

static void act_hold(void *arg)
{
	held_move = (int)(intptr_t)arg;
	strcpy(held_path, chosen_path);
	if (!strcmp(chosen_path, dir)) {
		dir_up();
	} else {
		go(P_FILES);
	}
	say(held_move ? "Now open the folder to move it to"
		      : "Now open the folder to copy it to");
}

static void name_typed(const char *name)
{
	char copy[128], up[sizeof(dir)];

	snprintf(copy, sizeof(copy), "%s", name);
	if (files_rename(chosen_path, copy)) {
		say(why(errno));
		return;
	}
	snprintf(up, sizeof(up), "%s", chosen_path);
	*strrchr(up, '/') = 0;
	shelf_refresh();
	show_dir(up, copy);
}

static void act_rename(void *arg)
{
	const char *name = base_name(chosen_path);

	(void)arg;
	if (strlen(name) >= sizeof(typing.text))
		say("This name is too long to change here");
	else
		start_typing("Rename", "New name for", name, name, name_typed);
}

static void act_delete_now(void *arg)
{
	char up[sizeof(dir)];
	int bad = files_start(JOB_DELETE, chosen_path, NULL);

	(void)arg;
	if (!bad) {
		if (!strcmp(held_path, chosen_path))
			held_path[0] = 0;
		snprintf(up, sizeof(up), "%s", chosen_path);
		*strrchr(up, '/') = 0;
		show_dir(up, NULL);
	}
	job_started(bad);
}

static void build_file(void)
{
	struct entry e;
	char s[80], up[sizeof(dir)], size[32], when[32];
	enum kind k;

	back_row();
	if (files_stat(chosen_path, &e)) {
		note("It is not there any more.");
		return;
	}
	k = kind_of(e.name);
	if (!e.dir && k == K_PAGE)
		row("open", I_GLOBE, "Open in the web browser", NULL, NULL,
		    act_open_file, (void *)APP_BROWSER);
	if (!e.dir && k != K_OTHER)
		row("read", I_BOOK, "Open in the reader", NULL, NULL,
		    act_open_file, (void *)APP_READER);
	snprintf(up, sizeof(up), "%s", chosen_path);
	*strrchr(up, '/') = 0;
	if (files_can_change(up[0] ? up : "/")) {
		row("copy", I_COPY, "Copy", NULL, NULL, act_hold, (void *)0);
		row("move", I_CUT, "Move", NULL, NULL, act_hold, (void *)1);
		row("rename", I_PEN, "Rename", NULL, NULL, act_rename, NULL);
		row("delete", I_TRASH, "Delete", NULL, NULL, GO(P_DELETE));
	} else if (!e.dir) {
		row("copy", I_COPY, "Copy", NULL, NULL, act_hold, (void *)0);
	}
	strftime(when, sizeof(when), "%-d %B %Y", localtime(&e.changed));
	if (e.dir) {
		snprintf(s, sizeof(s), "Folder, changed %s", when);
	} else {
		sys_human(e.size, size, sizeof(size));
		snprintf(s, sizeof(s), "%s, changed %s", size, when);
	}
	note("%s\n%s%s", chosen_path, s,
	     !e.dir && k == K_OTHER ? "\nNothing here can open this kind of "
				      "file." : "");
}

static void build_delete(void)
{
	struct entry e = { .dir = 0 };

	files_stat(chosen_path, &e);
	row("no", I_LEFT, "Keep it", NULL, NULL, GO(P_FILE));
	row("yes", I_TRASH, "Delete for good", NULL, NULL, act_delete_now,
	    NULL);
	note(e.dir ? "%s and everything in it will be gone."
		   : "%s will be gone.", base_name(chosen_path));
}

static const char *file_title(void) { return base_name(chosen_path); }

/* ---- Bluetooth ---- */

static const char *bt_icon(const struct bt_device *d)
{
	const char *i = d->icon;

	return strstr(i, "keyboard")					? I_KEYBOARD
	       : strstr(i, "mouse") || strstr(i, "tablet")		? I_MOUSE
	       : strstr(i, "gaming")					? I_GAMEPAD
	       : strstr(i, "audio")					? I_HEADPHONES
	       : strstr(i, "phone")					? I_PHONE
	       : strstr(i, "computer")					? I_COMPUTER
									: I_BT;
}

static void act_bt_power(void *arg)
{
	bt_set_power((int)(intptr_t)arg);
	say(arg ? "Switching on..." : "Switching off...");
}

static void act_bt_search(void *arg) { bt_search((int)(intptr_t)arg); }
static void act_bt_visible(void *arg) { bt_set_visible((int)(intptr_t)arg); }

static void act_bt_device(void *arg)
{
	bt_chosen = *(struct bt_device *)arg;
	if (bt_status()->searching) /* it gets in the way of connecting */
		bt_search(0);
	go(P_BT_DEVICE);
}

static void act_bt_do(void *arg)
{
	void (*fn[])(const char *) = { bt_pair, bt_connect, bt_disconnect,
				       bt_cancel };

	fn[(intptr_t)arg](bt_chosen.path);
	rebuild();
}

static void act_bt_forget(void *arg)
{
	(void)arg;
	bt_forget(bt_chosen.path);
	go(P_BT);
	say("Device forgotten");
}

static const char *near(int rssi)
{
	return rssi >= -60 ? "Close by" : rssi >= -80 ? "Nearby" : "Far away";
}

static void build_bt(void)
{
	const struct bt_status *b = bt_status();
	int n = bt_devices(bt_list, MAX_BT), others = 0;
	char s[128];

	back_row();
	if (!b->service) {
		note("The Bluetooth service is not running. It may still be "
		     "starting: this page checks again by itself.");
		return;
	}
	if (!b->available) {
		note("No Bluetooth chip was found. It needs a kernel with "
		     "Bluetooth switched on, and the chip's firmware.");
		return;
	}
	row("power", I_BT, "Bluetooth", NULL, b->powered ? "On" : "Off",
	    act_bt_power, (void *)(intptr_t)!b->powered);
	if (!b->powered)
		return;
	row("search", I_REDO, b->searching ? "Stop searching"
					   : "Search for devices",
	    NULL, b->searching ? "Searching..." : NULL, act_bt_search,
	    (void *)(intptr_t)!b->searching);
	for (int i = 0; i < n; i++) {
		struct bt_device *d = &bt_list[i];

		if (d->paired) {
			if (d->battery >= 0)
				snprintf(s, sizeof(s), "%d%%", d->battery);
			row(d->path, bt_icon(d), d->name,
			    d->connected ? "Connected" : "Not connected",
			    d->battery >= 0 ? s : NULL, act_bt_device, d);
			continue;
		}
		/* Things that only show a number are beacons and the like. */
		if (!d->rssi || (d->name[0] && strlen(d->name) == 17 &&
				 d->name[2] == '-' && d->name[5] == '-'))
			continue;
		row(d->path, bt_icon(d), d->name, near(d->rssi), "New",
		    act_bt_device, d);
		others++;
	}
	if (b->searching && !others)
		note("Nothing new found yet. Switch the other device to "
		     "pairing first.");
	row("visible", I_EYE, "Let other devices find this",
	    "For three minutes", b->visible ? "On" : "Off", act_bt_visible,
	    (void *)(intptr_t)!b->visible);
	note("This reader is called %s\nIts address is %s", b->name,
	     b->address);
}

static const char *bt_device_title(void) { return bt_chosen.name; }

static void build_bt_device(void)
{
	struct bt_device *d = &bt_chosen;
	int n = bt_devices(bt_list, MAX_BT), found = 0;
	const char *busy = bt_status()->busy;
	char s[32];

	for (int i = 0; i < n; i++)
		if (!strcmp(bt_list[i].path, d->path)) {
			*d = bt_list[i];
			found = 1;
		}
	back_row();
	if (!found) {
		note("This device is out of reach. Search again to find it.");
		return;
	}
	if (busy)
		row("do", I_BT, busy, "Choose this to stop", NULL, act_bt_do,
		    (void *)3);
	else if (!d->paired)
		row("do", I_BT, "Pair and connect", NULL, NULL, act_bt_do,
		    (void *)0);
	else if (!d->connected)
		row("do", I_BT, "Connect", NULL, NULL, act_bt_do, (void *)1);
	else
		row("do", I_CROSS, "Disconnect", NULL, NULL, act_bt_do,
		    (void *)2);
	if (d->paired)
		row("forget", I_TRASH, "Forget this device", NULL, NULL,
		    act_bt_forget, NULL);
	row("state", bt_icon(d), "State", NULL,
	    d->connected ? "Connected" : d->paired ? "Paired" : "Not paired",
	    NULL, NULL);
	if (d->battery >= 0) {
		snprintf(s, sizeof(s), "%d%%", d->battery);
		row("bat", I_BOLT, "Battery", NULL, s, NULL, NULL);
	}
	if (d->rssi) {
		snprintf(s, sizeof(s), "%s", near(d->rssi));
		row("sig", I_WIFI, "Distance", NULL, s, NULL, NULL);
	}
	row("addr", I_INFO, "Address", NULL, d->address, NULL, NULL);
}

static void act_bt_answer(void *arg)
{
	bt_answer((int)(intptr_t)arg);
	go(asked_from);
}

static void build_bt_ask(void)
{
	const struct bt_question *q = bt_question();
	lv_obj_t *l;

	if (q->kind == ASK_ALLOW) {
		note("%s wants to connect to this reader.", q->device);
	} else {
		note(q->kind == ASK_TYPE_CODE
			     ? "Type this code on %s and press Enter:"
			     : "Does %s show the same code?", q->device);
		l = text(list, &font_title, q->code);
		lv_obj_set_width(l, lv_obj_get_width(list));
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_letter_space(l, 12, 0);
		lv_obj_set_style_pad_ver(l, 40, 0);
	}
	if (q->kind != ASK_TYPE_CODE)
		row("yes", I_CHECK, q->kind == ASK_ALLOW ? "Allow"
							 : "Yes, pair",
		    NULL, NULL, act_bt_answer, (void *)1);
	row("no", I_CROSS, q->kind == ASK_TYPE_CODE ? "Close"
			   : q->kind == ASK_ALLOW   ? "Refuse"
						    : "No, cancel",
	    NULL, NULL, act_bt_answer, (void *)0);
}

/* ---- the rest ---- */

static void build_wifi(void)
{
	struct wifi_status w;
	char s[200];

	back_row();
	wifi_status(&w);
	if (!w.available) {
		note("The Wi-Fi service is not answering. It may still be "
		     "starting: this page checks again by itself.");
		return;
	}
	if (w.connected) {
		snprintf(s, sizeof(s), "%s   %s   %s",
			 w.ip[0] ? w.ip : "Getting an address...",
			 band(w.freq), w.dbm ? signal_text(w.dbm) : "");
		row("current", I_CHECK, w.name, s, NULL, NULL, NULL);
		row("disconnect", I_CROSS, "Disconnect", NULL, NULL,
		    act_disconnect, NULL);
	} else {
		row("reconnect", I_WIFI, "Connect to a saved network", NULL,
		    NULL, act_reconnect, NULL);
	}
	row("scan", I_REDO, "Search again", NULL, NULL, act_scan, NULL);

	nnets = wifi_networks(nets, MAX_NETS);
	for (int i = 0; i < nnets; i++) {
		if (w.connected && nets[i].saved_id == w.current_id &&
		    nets[i].saved_id >= 0)
			snprintf(s, sizeof(s), "%s signal, connected",
				 signal_text(nets[i].dbm));
		else
			snprintf(s, sizeof(s), "%s signal%s%s",
				 signal_text(nets[i].dbm),
				 nets[i].saved_id >= 0 ? ", saved" : "",
				 nets[i].sec == SEC_OPEN ? ", no password"
							 : "");
		row(nets[i].name, nets[i].sec == SEC_OPEN ? I_WIFI : I_LOCK,
		    nets[i].name, s, NULL, act_net, &nets[i]);
	}
	if (!nnets)
		note("No networks found yet.");
}

static void build_net(void)
{
	back_row();
	row("join", I_WIFI, "Connect", chosen.name, NULL, act_join_saved, NULL);
	if (chosen.sec == SEC_PSK || chosen.sec == SEC_SAE)
		row("newpass", I_LOCK, "Change password", NULL, NULL,
		    act_new_pass, NULL);
	row("forget", I_CROSS, "Forget this network", NULL, NULL, act_forget,
	    NULL);
}

static void build_storage(void)
{
	char s[128], f[32], t[32];
	int n = sys_volumes(vols, 4);

	back_row();
	for (int i = 0; i < n; i++) {
		struct volume *v = &vols[i];

		sys_human(v->total, t, sizeof(t));
		if (v->mount[0]) {
			sys_human(v->free, f, sizeof(f));
			snprintf(s, sizeof(s), "%s free of %s", f, t);
		} else {
			snprintf(s, sizeof(s), "%s, not in use", t);
		}
		row("vol", v->removable ? I_SD : I_DISK, v->title, s, NULL,
		    NULL, NULL);
		if (v->mount[0] && v->total)
			meter((int)((v->total - v->free) * 100 / v->total));
		if (v->removable && !(v->with_system && v->mount[0]))
			row(v->device, v->mount[0] ? I_CROSS : I_CHECK,
			    v->mount[0] ? "Remove card safely" : "Use this card",
			    NULL, NULL, act_volume, v);
	}
	if (n == 1 && !vols[0].with_system)
		note("No SD card. Put one in and it shows up here.");
}

static void build_battery(void)
{
	struct battery b;
	char s[128];

	sys_battery(&b);
	back_row();
	if (!b.present) {
		note("No battery information on this kernel.");
		return;
	}
	if (b.percent >= 0) {
		snprintf(s, sizeof(s), "%s%d%%", b.estimated ? "About " : "",
			 b.percent);
		row("level", I_BOLT, s,
		    b.charging  ? "Charging"
		    : b.full    ? "Full"
		    : b.plugged ? "Plugged in, charging paused"
				: "On battery",
		    NULL, NULL, NULL);
		meter(b.percent);
	}
	if (b.microvolts) {
		snprintf(s, sizeof(s), "%.2f V", b.microvolts / 1e6);
		row("volt", NULL, "Voltage", NULL, s, NULL, NULL);
	}
	if (b.have_charger_temp) {
		snprintf(s, sizeof(s), "%.0f °C", b.charger_mc / 1000.0);
		row("ct", I_TEMP, "Charger", NULL, s, NULL, NULL);
	}
	if (b.have_board_temp) {
		snprintf(s, sizeof(s), "%.0f °C", b.board_mc / 1000.0);
		row("bt", I_TEMP, "Power chip", NULL, s, NULL, NULL);
	}
	if (b.estimated)
		note("The level is worked out from the voltage, so it can jump "
		     "by several percent when you plug in.");
	if (b.plugged && !b.charging && !b.full)
		note("Charging pauses at 3.95 V to make the battery last "
		     "longer, and starts again below 3.75 V.");
}

static void build_settings(void)
{
	char s[64];
	int ps = wifi_power_save();

	back_row();
	zone_text(config.utc_offset_min, s, sizeof(s));
	row("zone", I_CLOCK, "Time zone", NULL, s, GO(P_ZONE));
	row("24h", I_CLOCK, "Clock", NULL,
	    config.clock_24h ? "24 hour" : "12 hour", act_24h, NULL);
	if (config.full_every == 1)
		snprintf(s, sizeof(s), "Every screen");
	else if (config.full_every)
		snprintf(s, sizeof(s), "Every %d screens", config.full_every);
	else
		snprintf(s, sizeof(s), "Never");
	row("ghost", I_CONTRAST, "Clear ghosting",
	    "Flashes the screen", s, act_ghost, NULL);
	row("clean", I_ERASER, "Clear the screen now", NULL, NULL, act_clean,
	    NULL);
	if (ps >= 0)
		row("ps", I_WIFI, "Wi-Fi power saving",
		    "Slower replies, longer battery life", ps ? "On" : "Off",
		    act_wifi_ps, (void *)(intptr_t)ps);
	row("about", I_INFO, "About this device", NULL, NULL, GO(P_ABOUT));
}

static void build_zone(void)
{
	/* Whole hours, and the offsets in use that are not. */
	static const int odd[] = { -570, -210, 210, 270, 330, 345, 390, 525,
				   570, 630, 765 };
	char id[16], s[16];
	int k = 0;

	back_row();
	note("Summer time is not automatic: pick the new offset when the "
	     "clocks change.");
	for (int h = -12; h <= 14; h++) {
		int m = h * 60;

		for (; k < 11 && odd[k] < m; k++) {
			zone_text(odd[k], s, sizeof(s));
			snprintf(id, sizeof(id), "z%d", odd[k]);
			row(id, odd[k] == config.utc_offset_min ? I_CHECK
								: NULL,
			    s, NULL, NULL, act_zone, (void *)(intptr_t)odd[k]);
		}
		zone_text(m, s, sizeof(s));
		snprintf(id, sizeof(id), "z%d", m);
		row(id, m == config.utc_offset_min ? I_CHECK : NULL, s, NULL,
		    NULL, act_zone, (void *)(intptr_t)m);
	}
}

static void build_about(void)
{
	char s[256], line[256];
	struct wifi_status w;
	struct utsname u;
	double up = 0;
	FILE *f;

	back_row();
	if (!sys_read("/proc/device-tree/model", s, sizeof(s)))
		row("m", I_CHIP, s, NULL, NULL, NULL, NULL);
	strcpy(s, "Linux");
	if ((f = fopen(sys_path("/etc/os-release"), "r"))) {
		while (fgets(line, sizeof(line), f))
			if (sscanf(line, "PRETTY_NAME=\"%255[^\"]", s) == 1)
				break;
		fclose(f);
	}
	row("os", NULL, "System", s, NULL, NULL, NULL);
	uname(&u);
	row("k", NULL, "Kernel", u.release, NULL, NULL, NULL);
	if (!sys_read("/proc/uptime", s, sizeof(s)) &&
	    sscanf(s, "%lf", &up) == 1) {
		int m = (int)(up / 60);

		if (m >= 1440)
			snprintf(s, sizeof(s), "%d d %d h", m / 1440,
				 m / 60 % 24);
		else
			snprintf(s, sizeof(s), "%d h %d min", m / 60, m % 60);
		row("up", NULL, "Running for", NULL, s, NULL, NULL);
	}
	if ((f = fopen(sys_path("/proc/meminfo"), "r"))) {
		long total = 0, avail = 0;

		while (fgets(line, sizeof(line), f)) {
			sscanf(line, "MemTotal: %ld", &total);
			sscanf(line, "MemAvailable: %ld", &avail);
		}
		fclose(f);
		snprintf(s, sizeof(s), "%ld of %ld MB used",
			 (total - avail) / 1024, total / 1024);
		row("mem", NULL, "Memory", NULL, s, NULL, NULL);
	}
	wifi_status(&w);
	if (w.connected && w.ip[0]) {
		snprintf(s, sizeof(s), "ssh root@%s", w.ip);
		row("ssh", NULL, "Remote access", s, NULL, NULL, NULL);
	}
}

static void build_power(void)
{
	back_row();
	row("off", I_POWER, "Turn off", NULL, NULL, act_confirm,
	    (void *)TURN_OFF);
	row("restart", I_REDO, "Restart", NULL, NULL, act_confirm,
	    (void *)RESTART);
	if (!access(sys_path(BOOT_TOOL), X_OK) &&
	    !sys_run((const char *const[]){ BOOT_TOOL, "available", NULL }))
		row("android", I_PHONE, "Start Android", NULL, NULL,
		    act_confirm, (void *)TO_ANDROID);
}

static void build_confirm(void)
{
	static const struct { const char *icon, *title; } yes[] = {
		[TURN_OFF] = { I_POWER, "Turn off now" },
		[RESTART] = { I_REDO, "Restart now" },
		[TO_ANDROID] = { I_PHONE, "Start Android now" },
	};

	row("no", I_LEFT, "Cancel", NULL, NULL, GO(P_POWER));
	row("yes", yes[power_way].icon, yes[power_way].title, NULL, NULL,
	    act_power_now, NULL);
}

static void build_busy(void)
{
	lv_obj_t *l = text(lv_screen_active(), &font_title, "Opening...");

	lv_obj_center(l);
}

static const char *type_title(void) { return typing.title; }

static const struct {
	const char *title;
	void (*build)(void);
	const char *(*title_now)(void);
} pages[] = {
	[P_HOME] = { NULL, build_home },
	[P_MENU] = { "Menu", build_menu },
	[P_WIFI] = { "Wi-Fi", build_wifi },
	[P_NET] = { "Saved network", build_net },
	[P_TYPE] = { "", build_type, type_title },
	[P_FILES] = { "", build_files, files_title },
	[P_FILE] = { "", build_file, file_title },
	[P_DELETE] = { "Are you sure?", build_delete },
	[P_BT] = { "Bluetooth", build_bt },
	[P_BT_DEVICE] = { "", build_bt_device, bt_device_title },
	[P_BT_ASK] = { "Pairing", build_bt_ask },
	[P_STORAGE] = { "Storage", build_storage },
	[P_BATTERY] = { "Battery", build_battery },
	[P_SETTINGS] = { "Settings", build_settings },
	[P_ZONE] = { "Time zone", build_zone },
	[P_ABOUT] = { "About this device", build_about },
	[P_POWER] = { "Power", build_power },
	[P_CONFIRM] = { "Are you sure?", build_confirm },
	[P_BUSY] = { NULL, build_busy },
};

/* Date on the left; Wi-Fi, clock and battery on the right. */
static void build_status(lv_obj_t *scr, int w)
{
	struct wifi_status wf;
	struct battery b;
	time_t now = time(NULL);
	lv_obj_t *o;
	char s[64];
	int x = w - PAD;

	sys_battery(&b);
	wifi_status(&wf);
	if (b.percent >= 0) {
		snprintf(s, sizeof(s), "%d%%", b.percent);
		o = text(scr, &font_small, s);
		lv_obj_update_layout(o);
		x -= lv_obj_get_width(o);
		lv_obj_set_pos(o, x, 16);
		x -= 46;
		o = box(scr, x, 20, 32, 20);
		lv_obj_set_style_border_width(o, 2, 0);
		lv_obj_set_style_border_color(o, lv_color_black(), 0);
		line(scr, x + 33, 26, 3, 8);
		if (b.percent > 4)
			line(scr, x + 4, 24, 24 * LV_MIN(b.percent, 100) / 100,
			     12);
		x -= 14;
	}
	snprintf(s, sizeof(s), "%s%s%s", wf.connected ? I_WIFI "   " : "",
		 bt_status()->powered ? I_BT "   " : "",
		 b.plugged ? I_BOLT "   " : "");
	if (clock_is_set())
		clock_text(s + strlen(s), sizeof(s) - strlen(s));
	o = text(scr, &font_small, s);
	lv_obj_update_layout(o);
	lv_obj_set_pos(o, x - lv_obj_get_width(o), 16);

	if (clock_is_set())
		strftime(s, sizeof(s), "%A %-d %B", localtime(&now));
	else
		snprintf(s, sizeof(s), "Connect to Wi-Fi to set the clock");
	o = text(scr, &font_small, s);
	lv_obj_set_pos(o, PAD, 16);
}

static void rebuild(void)
{
	lv_obj_t *scr = lv_screen_active(), *o;
	int w = lv_obj_get_width(scr), h = lv_obj_get_height(scr), top;
	int scroll = list ? lv_obj_get_scroll_y(list) : 0;
	uint32_t key = keyboard ? lv_buttonmatrix_get_selected_button(keyboard)
				: LV_BUTTONMATRIX_BUTTON_NONE;
	char want[64];

	snprintf(want, sizeof(want), "%s", focus_id);
	lv_group_remove_all_objs(group);
	lv_obj_clean(scr);
	keyboard = typed_label = NULL;
	nrows = 0;

	if (page != P_BUSY)
		build_status(scr, w);
	top = STATUS_H + 104;
	if (pages[page].title) {
		o = text(scr, &font_title, pages[page].title_now
						   ? pages[page].title_now()
						   : pages[page].title);
		lv_label_set_long_mode(o, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_size(o, w - 2 * PAD,
				lv_font_get_line_height(&font_title));
		lv_obj_set_pos(o, PAD, STATUS_H + 24);
		line(scr, PAD, top - 8, w - 2 * PAD, 6);
	}
	hint = text(scr, &font_small, "");
	lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -14);
	if (page != P_BUSY)
		hint_default();

	list = box(scr, PAD, top, w - 2 * PAD, h - HINT_H - top);
	lv_obj_set_scrollable(list, true);
	lv_obj_set_scroll_momentum(list, false);
	lv_obj_set_scroll_elastic(list, false);
	lv_obj_set_scroll_dir(list, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
	lv_obj_update_layout(scr);
	pages[page].build();
	lv_obj_update_layout(scr);
	if (page == P_HOME) /* the shelf keeps its own place */
		return;

	if (page == P_TYPE) {
		if (key != LV_BUTTONMATRIX_BUTTON_NONE)
			lv_buttonmatrix_set_selected_button(keyboard, key);
		return;
	}
	lv_obj_scroll_to_y(list, scroll, LV_ANIM_OFF);
	for (int i = 0; i < nrows; i++)
		if (!strcmp(rows[i].id, want))
			lv_group_focus_obj(lv_group_get_obj_by_index(group, i));
}

static void go(enum page p)
{
	char here[16];
	enum page old = page;

	if (page == P_MENU)
		strcpy(menu_focus, focus_id);
	focus_id[0] = 0;
	if (p == P_MENU && old != P_HOME)
		strcpy(focus_id, menu_focus);
	if (p == P_FILES && old == P_FILE)
		strcpy(focus_id, strcmp(chosen_path, dir)
					 ? file_id(base_name(chosen_path))
					 : "this");
	if (p == P_BT && old == P_BT_DEVICE)
		snprintf(focus_id, sizeof(focus_id), "%s", bt_chosen.path);
	if (p == P_FILES && old == P_MENU)
		dir[0] = 0;
	/* Past "Back", to what people come for. */
	if (p == P_FILE)
		strcpy(focus_id, kind_of(base_name(chosen_path)) == K_PAGE
					 ? "open" : "read");
	if (p == P_BT_DEVICE)
		strcpy(focus_id, "do");
	if (old == P_BT && p != P_BT && bt_status()->searching)
		bt_search(0);
	if (p == P_ZONE) {
		snprintf(here, sizeof(here), "z%d", config.utc_offset_min);
		strcpy(focus_id, here);
	}
	page = p;
	notice[0] = 0;
	lv_timer_pause(notice_timer);
	if (list)
		lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
	rebuild();
	app_new_screen();
	if (p == P_WIFI)
		wifi_scan();
	bt_accept_requests(p == P_BT || p == P_BT_DEVICE || p == P_BT_ASK);
}

/* ---- events ---- */

void ui_action(enum action a)
{
	if (page == P_BUSY)
		return;
	switch (a) {
	case ACT_POWER:
		if (page != P_POWER && page != P_CONFIRM)
			go(P_POWER);
		break;
	case ACT_BACK:
		if (page == P_HOME)
			go(P_MENU);
		else if (page == P_FILES && dir[0])
			dir_up();
		else if (page == P_BT_ASK)
			act_bt_answer((void *)0);
		else
			go(parent_of(page));
		break;
	case ACT_SELECT:
		app_send_key(LV_KEY_ENTER);
		break;
	case ACT_PREV:
		app_send_key(page == P_TYPE ? LV_KEY_LEFT : LV_KEY_PREV);
		break;
	case ACT_NEXT:
		app_send_key(page == P_TYPE ? LV_KEY_RIGHT : LV_KEY_NEXT);
		break;
	case ACT_PREV_HELD:
		app_send_key(page == P_TYPE ? LV_KEY_UP : LV_KEY_PREV);
		break;
	case ACT_NEXT_HELD:
		app_send_key(page == P_TYPE ? LV_KEY_DOWN : LV_KEY_NEXT);
		break;
	}
}

/* Wakes at the top of each minute, for the clock and the readings. */
static void every_minute(lv_timer_t *t)
{
	struct timespec now;

	clock_gettime(CLOCK_REALTIME, &now);
	lv_timer_set_period(t, 60000 - (now.tv_sec % 60) * 1000 -
				       now.tv_nsec / 1000000 + 20);
	input_rescan();
	if (page != P_BUSY && page != P_TYPE && page != P_WIFI)
		rebuild();
}

/* Bluetooth: call after bt_process(). */
void ui_bluetooth(void)
{
	const char *s;

	if (page == P_BUSY || !bt_changed())
		return;
	if (bt_question()->kind && page != P_BT_ASK) {
		asked_from = page == P_BT_DEVICE ? P_BT_DEVICE : P_BT;
		go(P_BT_ASK);
	} else if (!bt_question()->kind && page == P_BT_ASK) {
		go(asked_from);
	} else if (page == P_BT || page == P_BT_DEVICE || page == P_BT_ASK ||
		   page == P_MENU) {
		rebuild();
	}
	if ((s = bt_message()))
		say(s);
}

static void check_job(void)
{
	static const char *const done[] = { "", "Copied", "Moved", "Deleted" };
	static int last;
	int e, percent;
	enum files_job job = files_ended(&e);

	if (job) {
		shelf_refresh();
		if (page == P_FILES)
			rebuild();
		if (page != P_BUSY)
			say(e ? why(e) : done[job]);
	} else if (files_running(&percent) && percent != last) {
		last = percent;
		if (page == P_FILES)
			rebuild();
	}
}

static void every_two_seconds(lv_timer_t *t)
{
	static struct wifi_status last;
	struct wifi_status w;
	enum wifi_try r = wifi_connect_poll();

	(void)t;
	bt_poll();
	check_job();
	if (shelf_poll() && page == P_HOME)
		rebuild();
	if (r == TRY_OK)
		say(wifi_not_saved ? "Connected, but it could not be saved"
				   : "Connected");
	else if (r == TRY_BAD_PASSWORD)
		say("Wrong password");
	else if (r == TRY_FAILED)
		say("Could not connect");

	if (page == P_WIFI) {
		rebuild();
	} else if (page == P_MENU && (r == TRY_OK || r >= TRY_BAD_PASSWORD)) {
		rebuild();
	} else if (page == P_HOME || page == P_MENU) {
		/* Notice Wi-Fi coming and going without redrawing for every
		 * change in signal. */
		wifi_status(&w);
		if (w.connected != last.connected ||
		    w.connecting != last.connecting ||
		    w.available != last.available || strcmp(w.name, last.name))
			rebuild();
		last = w;
	}
}

static void style_init(void)
{
	lv_style_init(&st_row);
	lv_style_set_border_side(&st_row, LV_BORDER_SIDE_BOTTOM);
	lv_style_set_border_width(&st_row, 2);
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
}

void ui_init(lv_indev_t *keys)
{
	lv_obj_t *scr = lv_screen_active();

	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_set_style_text_color(scr, lv_color_black(), 0);
	lv_obj_set_scrollable(scr, false);
	style_init();
	group = lv_group_create();
	lv_indev_set_group(keys, group);
	notice_timer = lv_timer_create(notice_over, 6000, NULL);
	lv_timer_pause(notice_timer);
	lv_timer_create(every_minute, 100, NULL);
	lv_timer_create(every_two_seconds, 2000, NULL);
	shelf_init(&(struct shelf_handler){ shelf_open, shelf_menu });
	shelf_refresh();
	bt_init();
	page = P_HOME;
	rebuild();
}
