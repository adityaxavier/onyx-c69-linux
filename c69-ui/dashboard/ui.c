// SPDX-License-Identifier: GPL-2.0-only
/*
 * The screens. Each one is rebuilt from scratch whenever something changes;
 * the display daemon only drives pixels that differ, so that costs nothing on
 * the panel and leaves no state to keep in step.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>

#include "sys.h"
#include "ui.h"
#include "wifi.h"

LV_FONT_DECLARE(font_small)
LV_FONT_DECLARE(font_body)
LV_FONT_DECLARE(font_title)
LV_FONT_DECLARE(font_clock)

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

#define PAD 36
#define STATUS_H 56
#define HINT_H 52
#define MAX_NETS 24

enum page { P_HOME, P_WIFI, P_NET, P_PASS, P_STORAGE, P_BATTERY, P_SETTINGS,
	    P_ZONE, P_ABOUT, P_POWER, P_CONFIRM, P_BUSY };

static enum page page;
static lv_group_t *group;
static lv_obj_t *list, *hint, *keyboard, *pass_label;
static lv_style_t st_row, st_row_on, st_key, st_key_on;
static lv_timer_t *notice_timer;
static char notice[96];

/* Which row is focused, by name, so it survives a rebuild. */
static char focus_id[64], home_focus[64];

static struct wifi_net nets[MAX_NETS], chosen;
static int nnets;
static char pass[64];
static int key_set; /* letters, capitals, symbols */
static struct volume vols[4];
static int restart; /* on the confirm page: restart instead of power off */

static void go(enum page p);
static void rebuild(void);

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
		l = text(o, &font_body, right);
		lv_obj_align(l, LV_ALIGN_RIGHT_MID, -16, 0);
		lv_obj_update_layout(l);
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

static void battery_text(const struct battery *b, char *s, size_t n)
{
	if (b->percent < 0)
		snprintf(s, n, "Battery level unknown");
	else
		snprintf(s, n, "%s%d%%%s", b->estimated ? "About " : "",
			 b->percent,
			 b->charging  ? ", charging"
			 : b->full    ? ", full"
			 : b->plugged ? ", plugged in, charging paused"
				      : "");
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
	else if (page == P_PASS)
		lv_label_set_text(hint, "Page keys: move    Hold: up or down    "
					"Centre: type");
	else if (page == P_HOME)
		lv_label_set_text(hint, "Page keys: move    Centre: open");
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
	case P_NET:
	case P_PASS: return P_WIFI;
	case P_ZONE:
	case P_ABOUT: return P_SETTINGS;
	case P_CONFIRM: return P_POWER;
	default: return P_HOME;
	}
}

static void back_row(void)
{
	row("back", I_LEFT, "Back", NULL, NULL, GO(parent_of(page)));
}

static void act_read(void *arg)
{
	(void)arg;
	if (app_start_reader()) {
		say("The book reader is not installed yet");
		return;
	}
	go(P_BUSY);
}

void ui_reader_closed(int status)
{
	go(P_HOME);
	if (status == 127 || status == 126)
		say("The book reader could not be started");
	else if (status)
		say("The book reader stopped unexpectedly");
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
		pass[0] = 0;
		key_set = 0;
		go(P_PASS);
	}
}

static void act_join_saved(void *arg) { (void)arg; start_connect(NULL); }

static void act_new_pass(void *arg)
{
	(void)arg;
	pass[0] = 0;
	key_set = 0;
	go(P_PASS);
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
				 : "The card is ready at /mnt/sd");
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
	restart = (int)(intptr_t)arg;
	go(P_CONFIRM);
}

static void act_power_now(void *arg)
{
	lv_obj_t *scr = lv_screen_active(), *l;

	(void)arg;
	lv_group_remove_all_objs(group);
	lv_obj_clean(scr);
	l = text(scr, &font_title, restart ? "Restarting" : "Powered off");
	lv_obj_align(l, LV_ALIGN_CENTER, 0, -30);
	l = text(scr, &font_small,
		 restart ? "This takes about 15 seconds"
			 : "Hold the power button to start");
	lv_obj_align(l, LV_ALIGN_CENTER, 0, 30);
	app_clean_screen();
	app_finish_drawing();
	if (sys_run((const char *const[]){ restart ? "reboot" : "poweroff",
					   NULL })) {
		go(P_HOME);
		say("That did not work");
		return;
	}
	page = P_BUSY; /* the system is stopping: leave the picture alone */
}

/* ---- on-screen keyboard ---- */

#define K_SHIFT "ABC"
#define K_SMALL "abc"
#define K_SYM "#+"
#define K_JOIN "Connect"
#define K_SPACE "Space"
#define LAST_ROWS "\n", K_SPACE, I_DELETE, I_CROSS, K_JOIN, ""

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

static void show_pass(void)
{
	lv_label_set_text_fmt(pass_label, "%s_", pass);
}

static void key_pressed(lv_event_t *e)
{
	lv_obj_t *kb = lv_event_get_target(e);
	uint32_t sel = lv_buttonmatrix_get_selected_button(kb);
	const char *k = sel == LV_BUTTONMATRIX_BUTTON_NONE
				? NULL : lv_buttonmatrix_get_button_text(kb, sel);
	size_t n = strlen(pass);

	if (!k)
		return;
	if (!strcmp(k, K_SHIFT) || !strcmp(k, K_SMALL) || !strcmp(k, K_SYM)) {
		key_set = !strcmp(k, K_SHIFT) ? 1 : !strcmp(k, K_SYM) ? 2 : 0;
		lv_buttonmatrix_set_map(kb, key_set == 1   ? keys_caps
					    : key_set == 2 ? keys_sym
							   : keys_small);
	} else if (!strcmp(k, I_DELETE)) {
		if (n)
			pass[n - 1] = 0;
		show_pass();
	} else if (!strcmp(k, I_CROSS)) {
		go(P_WIFI);
	} else if (!strcmp(k, K_JOIN)) {
		if (n < 8)
			say("Wi-Fi passwords have at least 8 characters");
		else
			start_connect(pass);
	} else if (n < sizeof(pass) - 1) {
		pass[n] = !strcmp(k, K_SPACE) ? ' ' : k[0];
		pass[n + 1] = 0;
		show_pass();
	}
}

static void build_pass(void)
{
	lv_obj_t *scr = lv_screen_active(), *o;
	int w = lv_obj_get_width(scr);

	lv_obj_set_hidden(list, true);
	o = text(scr, &font_small, "Password for");
	lv_obj_set_pos(o, PAD, STATUS_H + 118);
	o = text(scr, &font_body, chosen.name);
	lv_label_set_long_mode(o, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(o, w - 2 * PAD, lv_font_get_line_height(&font_body));
	lv_obj_set_pos(o, PAD, STATUS_H + 152);

	o = box(scr, PAD, STATUS_H + 220, w - 2 * PAD, 150);
	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_pad_all(o, 14, 0);
	pass_label = text(o, &font_body, "");
	lv_label_set_long_mode(pass_label, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(pass_label, LV_PCT(100));
	show_pass();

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
	lv_obj_t *scr = lv_screen_active(), *o;
	struct wifi_status w;
	struct battery b;
	char s[128], t[64], f[32], n[32];
	time_t now = time(NULL);

	if (clock_is_set()) {
		clock_text(s, sizeof(s));
		o = text(scr, &font_clock, s);
		lv_obj_align(o, LV_ALIGN_TOP_MID, 0, STATUS_H + 26);
		strftime(s, sizeof(s), "%A %-d %B", localtime(&now));
		o = text(scr, &font_body, s);
		lv_obj_align(o, LV_ALIGN_TOP_MID, 0, STATUS_H + 196);
	} else {
		o = text(scr, &font_title, "Clock not set");
		lv_obj_align(o, LV_ALIGN_TOP_MID, 0, STATUS_H + 70);
		o = text(scr, &font_body, "Connect to Wi-Fi to set it");
		lv_obj_align(o, LV_ALIGN_TOP_MID, 0, STATUS_H + 136);
	}

	row("read", I_BOOK, "Read", "Open your books", NULL, act_read, NULL);

	wifi_status(&w);
	if (!w.available)
		snprintf(s, sizeof(s), "Not available");
	else if (w.connected)
		snprintf(s, sizeof(s), "%s", w.name);
	else
		snprintf(s, sizeof(s), w.connecting ? "Connecting..."
						    : "Not connected");
	row("wifi", I_WIFI, "Wi-Fi", s, NULL, GO(P_WIFI));

	sys_volumes(vols, 1);
	sys_human(vols[0].free, f, sizeof(f));
	sys_human(vols[0].total, n, sizeof(n));
	snprintf(s, sizeof(s), "%s free of %s", f, n);
	row("storage", I_DISK, "Storage", s, NULL, GO(P_STORAGE));

	sys_battery(&b);
	battery_text(&b, t, sizeof(t));
	row("battery", I_BOLT, "Battery", t, NULL, GO(P_BATTERY));
	row("settings", I_COG, "Settings", "Clock, display, about", NULL,
	    GO(P_SETTINGS));
	row("power", I_POWER, "Power", "Turn off or restart", NULL,
	    GO(P_POWER));
}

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
		if (v->removable)
			row(v->device, v->mount[0] ? I_CROSS : I_CHECK,
			    v->mount[0] ? "Remove card safely" : "Use this card",
			    NULL, NULL, act_volume, v);
	}
	if (n == 1)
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
	row("off", I_POWER, "Turn off", NULL, NULL, act_confirm, (void *)0);
	row("restart", I_REDO, "Restart", NULL, NULL, act_confirm, (void *)1);
}

static void build_confirm(void)
{
	row("no", I_LEFT, "Cancel", NULL, NULL, GO(P_POWER));
	row("yes", restart ? I_REDO : I_POWER,
	    restart ? "Restart now" : "Turn off now", NULL, NULL,
	    act_power_now, NULL);
}

static void build_busy(void)
{
	lv_obj_t *l = text(lv_screen_active(), &font_title, "Opening...");

	lv_obj_center(l);
}

static const struct { const char *title; void (*build)(void); } pages[] = {
	[P_HOME] = { NULL, build_home },
	[P_WIFI] = { "Wi-Fi", build_wifi },
	[P_NET] = { "Saved network", build_net },
	[P_PASS] = { "Wi-Fi password", build_pass },
	[P_STORAGE] = { "Storage", build_storage },
	[P_BATTERY] = { "Battery", build_battery },
	[P_SETTINGS] = { "Settings", build_settings },
	[P_ZONE] = { "Time zone", build_zone },
	[P_ABOUT] = { "About this device", build_about },
	[P_POWER] = { "Power", build_power },
	[P_CONFIRM] = { "Are you sure?", build_confirm },
	[P_BUSY] = { NULL, build_busy },
};

static void build_status(lv_obj_t *scr, int w)
{
	struct wifi_status wf;
	struct battery b;
	lv_obj_t *o;
	char s[64];

	sys_battery(&b);
	wifi_status(&wf);
	if (page != P_HOME && clock_is_set()) {
		clock_text(s, sizeof(s));
		o = text(scr, &font_small, s);
		lv_obj_set_pos(o, PAD, 16);
	}
	snprintf(s, sizeof(s), "%s%s%s", wf.connected ? I_WIFI "   " : "",
		 b.plugged ? I_BOLT " " : "",
		 b.percent < 0     ? ""
		 : b.percent >= 88 ? "\xef\x89\x80"
		 : b.percent >= 63 ? "\xef\x89\x81"
		 : b.percent >= 38 ? "\xef\x89\x82"
		 : b.percent >= 13 ? "\xef\x89\x83"
				   : "\xef\x89\x84");
	o = text(scr, &font_small, s);
	lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -PAD, 16);
	(void)w;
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
	keyboard = pass_label = NULL;
	nrows = 0;

	if (page != P_BUSY)
		build_status(scr, w);
	top = page == P_HOME ? 312 : STATUS_H + 104;
	if (pages[page].title) {
		o = text(scr, &font_title, pages[page].title);
		lv_obj_set_pos(o, PAD, STATUS_H + 24);
		line(scr, PAD, top - 8, w - 2 * PAD, 3);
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

	if (page == P_PASS) {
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

	if (page == P_HOME)
		strcpy(home_focus, focus_id);
	focus_id[0] = 0;
	if (p == P_HOME)
		strcpy(focus_id, home_focus);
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
		if (page != P_HOME)
			go(parent_of(page));
		break;
	case ACT_SELECT:
		app_send_key(LV_KEY_ENTER);
		break;
	case ACT_PREV:
		app_send_key(page == P_PASS ? LV_KEY_LEFT : LV_KEY_PREV);
		break;
	case ACT_NEXT:
		app_send_key(page == P_PASS ? LV_KEY_RIGHT : LV_KEY_NEXT);
		break;
	case ACT_PREV_HELD:
		app_send_key(page == P_PASS ? LV_KEY_UP : LV_KEY_PREV);
		break;
	case ACT_NEXT_HELD:
		app_send_key(page == P_PASS ? LV_KEY_DOWN : LV_KEY_NEXT);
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
	if (page != P_BUSY && page != P_PASS && page != P_WIFI)
		rebuild();
}

static void every_two_seconds(lv_timer_t *t)
{
	static struct wifi_status last;
	struct wifi_status w;
	enum wifi_try r = wifi_connect_poll();

	(void)t;
	if (r == TRY_OK)
		say(wifi_not_saved ? "Connected, but it could not be saved"
				   : "Connected");
	else if (r == TRY_BAD_PASSWORD)
		say("Wrong password");
	else if (r == TRY_FAILED)
		say("Could not connect");

	if (page == P_WIFI) {
		rebuild();
	} else if (page == P_HOME && (r == TRY_OK || r >= TRY_BAD_PASSWORD)) {
		rebuild();
	} else if (page == P_HOME) {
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
	page = P_HOME;
	rebuild();
}
