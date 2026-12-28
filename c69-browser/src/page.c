// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cdp.h"
#include "helper_js.h"
#include "lvgl.h"
#include "libs/lodepng/lodepng.h"
#include "page.h"

#define MAX_PAGES 6
#define WORLD "c69"
#define SETTLE_MS 180      /* wait this long for a burst of changes to end */
#define PACE_MS 600        /* the panel cannot follow faster than this */
#define PACE_LOADING_MS 1500
#define PACE_IDLE_MS 5000  /* for pages that never stop moving */
#define IDLE_AFTER 6       /* pictures in a row that nobody asked for */

struct page {
	int id;
	char session[80], target[80], url[2048], title[256];
	char tried[2048]; /* typed without http(s)://, so http is worth a try */
	int loading, note_context;
	int ours; /* page_open() waits for its answer, with the reason */
};

static struct page pages[MAX_PAGES];
static int npages, next_id;
static struct page_events ev;
static char agent[512], books[512], downloads[512];
static char dl_guid[80], dl_name[256];
static char first[2048]; /* asked for before there was a page */
static int view_w, view_h, shown = 1, dead;
static double scale = 2;

static int capturing, unsure, unasked;
static int64_t due, last_capture, capture_started;
static uint8_t *last_png;
static size_t last_png_len;

static int64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static struct page *top(void) { return npages ? &pages[npages - 1] : NULL; }

static struct page *by_id(int id)
{
	for (int i = 0; i < npages; i++)
		if (pages[i].id == id)
			return &pages[i];
	return NULL;
}

static struct page *by_session(const char *s)
{
	for (int i = 0; i < npages; i++)
		if (!strcmp(pages[i].session, s))
			return &pages[i];
	return NULL;
}

static void copy(char *to, size_t n, const char *from)
{
	snprintf(to, n, "%s", from);
}

static void call(const char *method, cJSON *params, cdp_cb cb)
{
	if (top())
		cdp_call(top()->session, method, params, cb, top()->id);
	else
		cJSON_Delete(params);
}

/* ---- pictures ---- */

static void want_picture(int in_ms)
{
	int64_t t = now_ms() + in_ms;

	if (!due || t < due)
		due = t;
}

/* The person did something: show the result without holding back. */
static void asked(void)
{
	unasked = 0;
	want_picture(SETTLE_MS);
}

static uint8_t *base64(const char *s, size_t *len)
{
	size_t n = strlen(s), k = 0;
	uint8_t *out = malloc(n / 4 * 3 + 3);
	uint32_t v = 0;
	int bits = 0;

	for (; out && *s && *s != '='; s++) {
		int c = *s;
		int d = c >= 'a'   ? c - 'a' + 26
			: c >= 'A' ? c - 'A'
			: c >= '0' ? c - '0' + 52
			: c == '+' ? 62 : 63;

		v = v << 6 | d;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[k++] = v >> bits;
		}
	}
	*len = k;
	return out;
}

static int pace(void)
{
	return unasked >= IDLE_AFTER ? PACE_IDLE_MS
	       : top()->loading	     ? PACE_LOADING_MS
				     : PACE_MS;
}

static void on_picture(const cJSON *r, const char *err, int id)
{
	unsigned char *px = NULL; /* LVGL's lodepng makes an lv_draw_buf_t */
	unsigned w, h;
	uint8_t *png;
	size_t n;
	int during = unsure;

	capturing = unsure = 0;
	last_capture = now_ms();
	if (!top() || top()->id != id || !shown)
		return;
	if (err) {
		want_picture(PACE_MS);
		return;
	}
	png = base64(js_str(r, "data"), &n);
	if (!png)
		return;
	if (n == last_png_len && !memcmp(png, last_png, n)) {
		free(png);
		return;
	}
	free(last_png);
	last_png = png;
	last_png_len = n;
	/* Taking a picture itself counts as a change to Chromium. Look once
	 * more; if nothing differs then, the page is at rest. */
	if (during)
		want_picture(pace());
	if (!lodepng_decode32(&px, &w, &h, png, n))
		ev.frame(((lv_draw_buf_t *)px)->data, w, h);
	if (px)
		lv_draw_buf_destroy((lv_draw_buf_t *)px);
}

static void take_picture(void)
{
	due = 0;
	capturing = 1;
	capture_started = now_ms();
	unasked++;
	call("Page.captureScreenshot",
	     cdp_params("{\"format\":\"png\",\"optimizeForSpeed\":true}"),
	     on_picture);
}

static void page_damaged(void)
{
	int64_t t = last_capture + pace() - now_ms();

	if (capturing)
		unsure = 1;
	else
		want_picture(t > SETTLE_MS ? (int)t : SETTLE_MS);
}

static void forget_picture(void)
{
	last_png_len = 0;
}

/* ---- scripts in our own world ---- */

static struct { char js[96]; cdp_cb cb; int page; } jobs[16];
static unsigned next_job;

static void on_world(const cJSON *r, const char *err, int job)
{
	struct page *p = by_id(jobs[job].page);
	cJSON *a;
	char *s;

	if (err || !p || p != top())
		return;
	/* The helper is there already, unless the page is a special one. */
	if (asprintf(&s, "%s\n%s", helper_js, jobs[job].js) < 0)
		return;
	a = cdp_params("{\"returnByValue\":true,\"userGesture\":true,"
		       "\"contextId\":%d}",
		       (int)js_num(r, "executionContextId"));
	cJSON_AddStringToObject(a, "expression", s);
	free(s);
	cdp_call(p->session, "Runtime.evaluate", a, jobs[job].cb, p->id);
}

static void run_js(const char *js, cdp_cb cb)
{
	int job = next_job++ % (sizeof(jobs) / sizeof(jobs[0]));
	cJSON *a;

	if (!top())
		return;
	copy(jobs[job].js, sizeof(jobs[job].js), js);
	jobs[job].cb = cb;
	jobs[job].page = top()->id;
	/* The main frame has the same id as its target. */
	a = cdp_params("{\"worldName\":\"" WORLD "\"}");
	cJSON_AddStringToObject(a, "frameId", top()->target);
	cdp_call(top()->session, "Page.createIsolatedWorld", a, on_world, job);
}

static const cJSON *js_value(const cJSON *r)
{
	return cJSON_GetObjectItemCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(r, "result"), "value");
}

/* ---- setting pages up ---- */

static void send_view(struct page *p)
{
	/* Chromium wants whole CSS pixels; one too many is cut off later. */
	cdp_call(p->session, "Emulation.setDeviceMetricsOverride",
		 cdp_params("{\"width\":%d,\"height\":%d,"
			    "\"deviceScaleFactor\":%.3f,\"mobile\":true}",
			    (int)((view_w + scale - .01) / scale),
			    (int)((view_h + scale - .01) / scale), scale),
		 NULL, 0);
}

static void screencast(struct page *p, int on)
{
	/* Tiny pictures: they only tell that something changed. */
	cdp_call(p->session, on ? "Page.startScreencast" : "Page.stopScreencast",
		 on ? cdp_params("{\"format\":\"jpeg\",\"quality\":1,"
				 "\"maxWidth\":16,\"maxHeight\":16}")
		    : NULL,
		 NULL, 0);
}

/* Gives the helper script its way to call us. Chromium forgets this when a new
 * address moves the page to another process, so it is repeated then. */
static void add_binding(const char *session)
{
	cdp_call(session, "Runtime.addBinding",
		 cdp_params("{\"name\":\"c69note\","
			    "\"executionContextName\":\"" WORLD "\"}"),
		 NULL, 0);
}

static void set_up(struct page *p)
{
	const char *s = p->session;
	cJSON *a;

	cdp_call(s, "Page.enable", NULL, NULL, 0);
	cdp_call(s, "Inspector.enable", NULL, NULL, 0);
	add_binding(s);
	a = cdp_params("{\"worldName\":\"" WORLD "\",\"runImmediately\":true}");
	cJSON_AddStringToObject(a, "source", helper_js);
	cdp_call(s, "Page.addScriptToEvaluateOnNewDocument", a, NULL, 0);
	a = cJSON_CreateObject();
	cJSON_AddStringToObject(a, "userAgent", agent);
	cdp_call(s, "Emulation.setUserAgentOverride", a, NULL, 0);
	cdp_call(s, "Emulation.setEmulatedMedia",
		 cdp_params("{\"features\":[{\"name\":\"prefers-reduced-motion\","
			    "\"value\":\"reduce\"},{\"name\":"
			    "\"prefers-color-scheme\",\"value\":\"light\"}]}"),
		 NULL, 0);
	send_view(p);
	cdp_call(s, "Runtime.runIfWaitingForDebugger", NULL, NULL, 0);
}

static void to_front(void)
{
	if (!top())
		return;
	forget_picture();
	call("Page.bringToFront", NULL, NULL);
	if (shown)
		screencast(top(), 1);
	asked();
	ev.changed();
}

static void attached(const cJSON *params)
{
	const cJSON *info = cJSON_GetObjectItemCaseSensitive(params,
							     "targetInfo");
	struct page *p;

	if (npages == MAX_PAGES) {
		cJSON *a = cJSON_CreateObject();

		cJSON_AddStringToObject(a, "targetId", js_str(info, "targetId"));
		cdp_call(NULL, "Target.closeTarget", a, NULL, 0);
		return;
	}
	if (top())
		screencast(top(), 0);
	p = &pages[npages++];
	memset(p, 0, sizeof(*p));
	p->id = ++next_id;
	copy(p->session, sizeof(p->session), js_str(params, "sessionId"));
	copy(p->target, sizeof(p->target), js_str(info, "targetId"));
	copy(p->url, sizeof(p->url), js_str(info, "url"));
	set_up(p);
	to_front();
	if (first[0]) {
		page_open(first);
		first[0] = 0;
	}
}

static void detached(const char *session)
{
	struct page *p = by_session(session);
	int was_top = p && p == top();

	if (!p)
		return;
	memmove(p, p + 1, (char *)&pages[npages] - (char *)(p + 1));
	npages--;
	if (!npages)
		cdp_call(NULL, "Target.createTarget",
			 cdp_params("{\"url\":\"about:blank\"}"), NULL, 0);
	else if (was_top)
		to_front();
}

static void on_version(const cJSON *r, const char *err, int arg)
{
	const char *s = js_str(r, "userAgent"), *h = strstr(s, "Headless");
	const char *end;

	(void)arg;
	/* Ordinary Chrome on Linux, but asking for the narrow layout. */
	if (!err && h) {
		snprintf(agent, sizeof(agent), "%.*s%s", (int)(h - s), s, h + 8);
		end = strstr(agent, " Safari/");
		if (end) {
			char rest[64];

			copy(rest, sizeof(rest), end);
			snprintf(agent + (end - agent),
				 sizeof(agent) - (end - agent), " Mobile%s",
				 rest);
		}
	}
	cdp_call(NULL, "Target.setAutoAttach",
		 cdp_params("{\"autoAttach\":true,\"flatten\":true,"
			    "\"waitForDebuggerOnStart\":true,"
			    "\"filter\":[{\"type\":\"page\"}]}"),
		 NULL, 0);
}

/* ---- going places ---- */

static const char *reason(const char *e)
{
	if (strstr(e, "INTERNET_DISCONNECTED") || strstr(e, "NETWORK_CHANGED") ||
	    strstr(e, "ADDRESS_UNREACHABLE") || strstr(e, "NETWORK_UNREACH"))
		return "There is no internet connection. Check Wi-Fi.";
	if (strstr(e, "NAME_NOT_RESOLVED") || strstr(e, "NAME_RESOLUTION"))
		return "No site was found at this address. Check the spelling, "
		       "and that Wi-Fi is connected.";
	if (strstr(e, "CERT_DATE"))
		return "The site's security certificate is out of date, or the "
		       "clock on this device is wrong.";
	if (strstr(e, "CERT") || strstr(e, "SSL"))
		return "A safe connection to this site is not possible.";
	if (strstr(e, "TIMED_OUT"))
		return "The site took too long to answer.";
	if (strstr(e, "REFUSED") || strstr(e, "RESET") || strstr(e, "CLOSED") ||
	    strstr(e, "EMPTY"))
		return "The site did not answer.";
	return "The page could not be loaded. Check that Wi-Fi is connected.";
}

static void navigate(struct page *p, const char *url);

static void on_navigate(const cJSON *r, const char *err, int id)
{
	struct page *p = by_id(id);
	const char *e = err ? err : js_str(r, "errorText");
	char url[2048];

	if (p)
		p->ours = 0;
	if (!p || !e[0] || js_num(r, "isDownload") ||
	    strstr(e, "ERR_ABORTED")) {
		if (p && e[0]) {
			p->loading = 0;
			ev.changed();
		}
		return;
	}
	if (p->tried[0] && !strstr(e, "NAME_") && !strstr(e, "INTERNET") &&
	    !strstr(e, "CERT")) {
		copy(url, sizeof(url), p->tried);
		p->tried[0] = 0;
		navigate(p, url);
		return;
	}
	p->loading = 0;
	p->tried[0] = 0;
	fprintf(stderr, "c69-browser: %s\n", e); /* no address: it is private */
	ev.changed();
	if (p == top())
		ev.failed(p->url, reason(e));
}

static void navigate(struct page *p, const char *url)
{
	cJSON *a = cJSON_CreateObject();

	copy(p->url, sizeof(p->url), url);
	p->title[0] = 0;
	p->loading = p->ours = 1;
	cJSON_AddStringToObject(a, "url", url);
	cdp_call(p->session, "Page.navigate", a, on_navigate, p->id);
	asked();
	ev.changed();
}

void page_open(const char *url)
{
	struct page *p = top();
	char s[2048];

	if (!p) {
		copy(first, sizeof(first), url);
		return;
	}
	p->tried[0] = 0;
	if (strstr(url, "://")) {
		navigate(p, url);
		return;
	}
	if (!strncmp(url, "localhost", 9) ||
	    strspn(url, "0123456789.") >= strcspn(url, ":/")) {
		snprintf(s, sizeof(s), "http://%s", url);
	} else {
		snprintf(p->tried, sizeof(p->tried), "http://%s", url);
		snprintf(s, sizeof(s), "https://%s", url);
	}
	navigate(p, s);
}

static int want_step;

static void on_history(const cJSON *r, const char *err, int id)
{
	const cJSON *list = cJSON_GetObjectItemCaseSensitive(r, "entries"), *e;
	int at = (int)js_num(r, "currentIndex") + want_step;
	struct page *p = by_id(id);

	if (err || !p || p != top())
		return;
	e = cJSON_GetArrayItem(list, at);
	/* The first entry of the first page is the empty one we start with. */
	if (at >= 0 && e && strcmp(js_str(e, "url"), "about:blank")) {
		asked();
		call("Page.navigateToHistoryEntry",
		     cdp_params("{\"entryId\":%d}", (int)js_num(e, "id")),
		     NULL);
	} else if (want_step < 0 && npages > 1) {
		cJSON *a = cJSON_CreateObject();

		cJSON_AddStringToObject(a, "targetId", p->target);
		cdp_call(NULL, "Target.closeTarget", a, NULL, 0);
	} else {
		ev.scrolled(-1);
	}
}

static void step(int n)
{
	want_step = n;
	call("Page.getNavigationHistory", NULL, on_history);
}

void page_back(void) { step(-1); }
void page_forward(void) { step(1); }
void page_stop(void) { call("Page.stopLoading", NULL, NULL); }

void page_reload(void)
{
	asked();
	forget_picture();
	call("Page.reload", NULL, NULL);
}

/* ---- acting on the page ---- */

static void on_scrolled(const cJSON *r, const char *err, int id)
{
	(void)id;
	if (err)
		return;
	want_picture(0);
	ev.scrolled(cJSON_IsTrue(js_value(r)));
}

void page_scroll(int direction)
{
	char s[64];

	unasked = 0;
	snprintf(s, sizeof(s), "c69.page(%d)", direction);
	run_js(s, on_scrolled);
}

void page_scroll_by(int dy)
{
	char s[64];

	unasked = 0;
	snprintf(s, sizeof(s), "c69.by(%d)", (int)(dy / scale));
	run_js(s, on_scrolled);
}

void page_tap(int x, int y)
{
	static const char *const steps[] = { "mouseMoved", "mousePressed",
					     "mouseReleased" };

	for (int i = 0; i < 3; i++)
		call("Input.dispatchMouseEvent",
		     cdp_params("{\"type\":\"%s\",\"x\":%.1f,\"y\":%.1f,"
				"\"button\":\"%s\",\"clickCount\":%d}",
				steps[i], x / scale, y / scale,
				i ? "left" : "none", i ? 1 : 0),
		     NULL);
	asked();
}

static void on_links(const cJSON *r, const char *err, int id)
{
	static struct link l[MAX_LINKS];
	const cJSON *a = js_value(r), *e;
	int n = 0;

	(void)id;
	if (err)
		return;
	cJSON_ArrayForEach(e, a) {
		int v[4];

		if (n == MAX_LINKS)
			break;
		for (int i = 0; i < 4; i++)
			v[i] = (int)(cJSON_GetNumberValue(
					     cJSON_GetArrayItem(e, i)) *
				     scale);
		l[n++] = (struct link){ v[0], v[1], v[2], v[3] };
	}
	ev.links(l, n);
}

void page_find_links(void) { run_js("c69.links()", on_links); }
void page_reveal(void) { asked(); run_js("c69.reveal()", NULL); }
void page_leave_field(void) { asked(); run_js("c69.leave()", NULL); }

void page_type(const char *utf8)
{
	cJSON *a = cdp_params("{\"type\":\"keyDown\"}");

	cJSON_AddStringToObject(a, "text", utf8);
	cJSON_AddStringToObject(a, "key", utf8);
	call("Input.dispatchKeyEvent", a, NULL);
	a = cdp_params("{\"type\":\"keyUp\"}");
	cJSON_AddStringToObject(a, "key", utf8);
	call("Input.dispatchKeyEvent", a, NULL);
	asked();
}

void page_key(const char *name)
{
	int enter = !strcmp(name, "Enter");

	for (int up = 0; up < 2; up++)
		call("Input.dispatchKeyEvent",
		     cdp_params("{\"type\":\"%s\",\"key\":\"%s\",\"code\":\"%s\","
				"\"windowsVirtualKeyCode\":%d%s}",
				up ? "keyUp" : "keyDown", name, name,
				enter ? 13 : 8,
				enter && !up ? ",\"text\":\"\\r\"" : ""),
		     NULL);
	asked();
}

void page_choose(int option)
{
	if (!top())
		return;
	/* In the frame that asked, which need not be the main one. */
	call("Runtime.evaluate",
	     cdp_params("{\"expression\":\"c69.choose(%d)\",\"contextId\":%d}",
			option, top()->note_context),
	     NULL);
	asked();
}

void page_answer(int ok)
{
	call("Page.handleJavaScriptDialog",
	     cdp_params("{\"accept\":%s}", ok ? "true" : "false"), NULL);
	asked();
}

void page_clear_data(void)
{
	call("Network.clearBrowserCookies", NULL, NULL);
	call("Network.clearBrowserCache", NULL, NULL);
	call("Storage.clearDataForOrigin",
	     cdp_params("{\"origin\":\"*\",\"storageTypes\":\"all\"}"), NULL);
}

/* ---- files ---- */

static const char *folder_for(const char *name, int *is_book)
{
	static const char *const ext[] = {
		"epub", "pdf", "mobi", "azw", "azw3", "fb2", "fbz", "djvu",
		"cbz", "cbr", "txt", "rtf", "doc", "docx", "chm", "zip", "html",
		"htm", "png", "jpg", "jpeg", "gif", "webp", "tif", "tiff" };
	const char *dot = strrchr(name, '.');

	*is_book = 0;
	for (size_t i = 0; dot && i < sizeof(ext) / sizeof(ext[0]); i++)
		if (!strcasecmp(dot + 1, ext[i]))
			*is_book = 1;
	return *is_book ? books : downloads;
}

/* A new file under a name that is safe and not taken yet. */
static int create(const char *name, int *is_book, char *used, size_t n)
{
	const char *dir = folder_for(name, is_book), *dot;
	char clean[160], path[1024];
	size_t k = 0, stem;
	int fd = -1;

	for (; *name == '.' || *name == ' '; name++)
		;
	dot = strrchr(name, '.');
	if (!dot || strlen(dot) > 8)
		dot = name + strlen(name);
	for (const char *s = name; *s && k < sizeof(clean) - 12; s++) {
		if (s < dot && k > sizeof(clean) - 24)
			s = dot; /* shorten the name, keep its ending */
		if (!*s)
			break;
		clean[k++] = (unsigned char)*s < 32 || strchr("/\\:*?\"<>|", *s)
				     ? '_' : *s;
	}
	clean[k] = 0;
	if (!k)
		strcpy(clean, "download");
	mkdir(dir, 0755);
	dot = strrchr(clean, '.');
	stem = dot && dot != clean ? (size_t)(dot - clean) : strlen(clean);
	for (int i = 1; i < 100; i++) {
		if (i == 1)
			snprintf(used, n, "%s", clean);
		else
			snprintf(used, n, "%.*s (%d)%s", (int)stem, clean, i,
				 clean + stem);
		snprintf(path, sizeof(path), "%s/%s", dir, used);
		fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
		if (fd >= 0 || errno != EEXIST)
			break;
	}
	return fd;
}

static int write_all(int fd, const void *data, size_t n)
{
	const char *p = data;

	while (n) {
		ssize_t w = write(fd, p, n);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		p += w;
		n -= w;
	}
	return 0;
}

static char inbox[512];

/* Chromium's account cannot write where the books are, so copy it over. The
 * folder belongs to that account: take nothing from it but a plain file. */
static void fetch_download(void)
{
	char path[1024], name[256] = "", buf[65536];
	int in, out = -1, ok = 0, is_book = 0;
	struct stat st;
	ssize_t n = -1;

	snprintf(path, sizeof(path), "%s/%s", inbox, dl_guid);
	in = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (in >= 0 && !fstat(in, &st) && S_ISREG(st.st_mode) &&
	    st.st_nlink == 1)
		out = create(dl_name, &is_book, name, sizeof(name));
	if (out >= 0) {
		while ((n = read(in, buf, sizeof(buf))) > 0)
			if (write_all(out, buf, n))
				break;
		ok = n == 0;
		if (close(out))
			ok = 0;
		if (!ok) {
			char bad[1024];

			snprintf(bad, sizeof(bad), "%s/%s",
				 is_book ? books : downloads, name);
			unlink(bad);
		}
	}
	if (in >= 0)
		close(in);
	unlink(path);
	ev.saved(ok ? name : dl_name, ok, is_book);
}

/* Chromium's account cannot read the person's files either: give it a copy.
 * Pictures that lie next to the file are not found that way. */
int page_open_file(const char *path)
{
	const char *dot = strrchr(path, '.');
	char copied[1024], url[1100], buf[65536];
	int in, out, ok = 0;
	ssize_t n;

	snprintf(copied, sizeof(copied), "%s/page.%s", inbox,
		 dot && !strcasecmp(dot, ".xhtml") ? "xhtml" : "html");
	in = open(path, O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return -1;
	unlink(copied); /* never write through something left there */
	out = open(copied, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
	if (out >= 0) {
		while ((n = read(in, buf, sizeof(buf))) > 0)
			if (write_all(out, buf, n))
				break;
		ok = n == 0;
		if (fchmod(out, 0644) || close(out))
			ok = 0;
	}
	close(in);
	if (!ok)
		return -1;
	snprintf(url, sizeof(url), "file://%s", copied);
	page_open(url);
	return 0;
}

static void on_pdf(const cJSON *r, const char *err, int id)
{
	struct page *p = by_id(id);
	char want[300], name[256] = "";
	int fd, ok = 0, is_book = 0;
	uint8_t *d;
	size_t n;

	snprintf(want, sizeof(want), "%.120s.pdf",
		 p && p->title[0] ? p->title : "Web page");
	d = err ? NULL : base64(js_str(r, "data"), &n);
	fd = d && n ? create(want, &is_book, name, sizeof(name)) : -1;
	if (fd >= 0) {
		ok = !write_all(fd, d, n);
		if (close(fd))
			ok = 0;
	}
	free(d);
	ev.saved(ok ? name : want, ok, is_book);
}

void page_save(void)
{
	/* Pages the shape of the screen, so the reader shows them full size. */
	call("Page.printToPDF",
	     cdp_params("{\"paperWidth\":4.45,\"paperHeight\":6,"
			"\"marginTop\":0.2,\"marginBottom\":0.2,"
			"\"marginLeft\":0.2,\"marginRight\":0.2}"),
	     on_pdf);
}

/* ---- events ---- */

static void note(struct page *p, const cJSON *params)
{
	cJSON *m = cJSON_Parse(js_str(params, "payload"));
	const cJSON *list, *o;
	char *names[200];
	int n = 0;

	if (p != top() || strcmp(js_str(params, "name"), "c69note"))
		goto out;
	p->note_context = (int)js_num(params, "executionContextId");
	if (!strcmp(js_str(m, "t"), "edit")) {
		ev.editing((int)js_num(m, "on"));
	} else if (!strcmp(js_str(m, "t"), "select")) {
		list = cJSON_GetObjectItemCaseSensitive(m, "options");
		cJSON_ArrayForEach(o, list)
			if (n < 200 && cJSON_IsString(o))
				names[n++] = o->valuestring;
		ev.select(names, n, (int)js_num(m, "at"));
	}
out:
	cJSON_Delete(m);
}

static void on_title(const cJSON *r, const char *err, int id)
{
	const cJSON *e = cJSON_GetArrayItem(
		cJSON_GetObjectItemCaseSensitive(r, "entries"),
		err ? -1 : (int)js_num(r, "currentIndex"));
	struct page *p = by_id(id);

	if (!p || !e)
		return;
	copy(p->url, sizeof(p->url), js_str(e, "url"));
	copy(p->title, sizeof(p->title), js_str(e, "title"));
	ev.changed();
}

static void on_event(const char *method, const cJSON *params,
		     const char *session)
{
	struct page *p = by_session(session);

	if (!strcmp(method, "Target.attachedToTarget")) {
		attached(params);
	} else if (!strcmp(method, "Target.detachedFromTarget")) {
		detached(js_str(params, "sessionId"));
	} else if (!strcmp(method, "Browser.downloadWillBegin")) {
		copy(dl_guid, sizeof(dl_guid), js_str(params, "guid"));
		copy(dl_name, sizeof(dl_name),
		     js_str(params, "suggestedFilename"));
		if (strspn(dl_guid, "0123456789abcdefABCDEF-") !=
		    strlen(dl_guid))
			dl_guid[0] = 0;
		ev.download_started(dl_name);
	} else if (!strcmp(method, "Browser.downloadProgress")) {
		const char *s = js_str(params, "state");

		if (!dl_guid[0] || strcmp(dl_guid, js_str(params, "guid")))
			return;
		if (!strcmp(s, "completed"))
			fetch_download();
		else if (!strcmp(s, "canceled"))
			ev.saved(dl_name, 0, 0);
		else
			return;
		dl_guid[0] = 0;
	}
	if (!p)
		return;
	if (!strcmp(method, "Page.screencastFrame")) {
		cdp_call(session, "Page.screencastFrameAck",
			 cdp_params("{\"sessionId\":%d}",
				    (int)js_num(params, "sessionId")),
			 NULL, 0);
		if (p == top())
			page_damaged();
	} else if (!strcmp(method, "Page.frameStartedLoading")) {
		if (strcmp(js_str(params, "frameId"), p->target))
			return;
		p->loading = 1;
		ev.changed();
	} else if (!strcmp(method, "Page.frameStoppedLoading")) {
		if (strcmp(js_str(params, "frameId"), p->target))
			return;
		p->loading = 0;
		if (p == top())
			asked();
		cdp_call(session, "Page.getNavigationHistory", NULL, on_title,
			 p->id);
		ev.changed();
	} else if (!strcmp(method, "Page.frameNavigated")) {
		const cJSON *f = cJSON_GetObjectItemCaseSensitive(params,
								  "frame");
		const char *bad = js_str(f, "unreachableUrl");

		add_binding(session);
		if (js_str(f, "parentId")[0])
			return;
		copy(p->url, sizeof(p->url), bad[0] ? bad : js_str(f, "url"));
		p->title[0] = 0;
		/* page_open() hears of its own failures in on_navigate(). */
		if (bad[0] && p == top() && !p->ours)
			ev.failed(p->url, reason(""));
		else if (!bad[0])
			p->tried[0] = 0;
		if (p == top())
			ev.editing(0);
		cdp_call(session, "Page.getNavigationHistory", NULL, on_title,
			 p->id);
		ev.changed();
	} else if (!strcmp(method, "Page.navigatedWithinDocument")) {
		cdp_call(session, "Page.getNavigationHistory", NULL, on_title,
			 p->id);
	} else if (!strcmp(method, "Page.javascriptDialogOpening")) {
		const char *type = js_str(params, "type");

		if (p != top() || !strcmp(type, "beforeunload"))
			cdp_call(session, "Page.handleJavaScriptDialog",
				 cdp_params("{\"accept\":true}"), NULL, 0);
		else
			ev.dialog(js_str(params, "message"),
				  strcmp(type, "alert"));
	} else if (!strcmp(method, "Runtime.bindingCalled")) {
		note(p, params);
	} else if (!strcmp(method, "Inspector.targetCrashed")) {
		p->loading = 0;
		if (p == top())
			ev.crashed();
	}
}

/* ---- the rest ---- */

int page_init(const struct page_events *e, const char *engine,
	      const char *user, const char *dir, const char *book_dir)
{
	cJSON *a;

	ev = *e;
	copy(books, sizeof(books), book_dir);
	snprintf(downloads, sizeof(downloads), "%s/Downloads", getenv("HOME"));
	snprintf(inbox, sizeof(inbox), "%s/inbox", dir);
	if (cdp_start(engine, user, dir, on_event))
		return -1;
	a = cdp_params("{\"behavior\":\"allowAndName\",\"eventsEnabled\":true}");
	cJSON_AddStringToObject(a, "downloadPath", inbox);
	cdp_call(NULL, "Browser.setDownloadBehavior", a, NULL, 0);
	cdp_call(NULL, "Browser.getVersion", NULL, on_version, 0);
	return 0;
}

int page_fd(void) { return dead ? -1 : cdp_fd(); }
int page_ready(void) { return npages > 0; }
const char *page_url(void) { return top() ? top()->url : ""; }
const char *page_title(void) { return top() ? top()->title : ""; }
int page_loading(void) { return top() && top()->loading; }

void page_stop_engine(void)
{
	cdp_stop();
	dead = 1;
}

int page_timeout(void)
{
	int64_t t;

	if (dead || !shown || (!capturing && !due))
		return -1;
	t = (capturing ? capture_started + 15000 : due) - now_ms();
	return t > 0 ? (int)t : 0;
}

void page_process(void)
{
	if (dead)
		return;
	if (cdp_read() < 0) {
		cdp_stop();
		dead = 1;
		npages = 0;
		ev.dead();
		return;
	}
	if (!shown || !top())
		return;
	if (capturing && now_ms() > capture_started + 15000)
		capturing = 0; /* lost, for example with its page */
	if (!capturing && due && now_ms() >= due)
		take_picture();
}

void page_set_view(int w, int h, double s)
{
	if (w == view_w && h == view_h && s == scale)
		return;
	view_w = w;
	view_h = h;
	scale = s;
	for (int i = 0; i < npages; i++)
		send_view(&pages[i]);
	if (top())
		asked();
}

void page_show(int on)
{
	if (on == shown)
		return;
	shown = on;
	if (!top())
		return;
	screencast(top(), on);
	if (on)
		asked();
}
