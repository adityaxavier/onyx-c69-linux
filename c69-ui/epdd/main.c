// SPDX-License-Identifier: GPL-2.0-only
/*
 * c69-epdd: owns the E-Ink panel and shows the framebuffer of whichever app
 * connected last. See include/c69_epd.h for the protocol.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "c69_epd.h"
#include "panel.h"

#define MAX_APPS 8
#define MAX_PENDING 64
#define DRAW_FRAMES 12  /* as verified upstream for a 1-bit update */
#define FLASH_FRAMES 14 /* and for a solid black or white fill */
#define SLEEP_AFTER_MS 10000

struct app {
	int fd; /* -1 until HELLO is answered it has no fb */
	uint8_t *fb;
	char path[92];
	uint32_t pending[MAX_PENDING];
	int npending;
	int dead;
};

/* What is on the glass, kept in tmpfs so that a restarted daemon can carry on
 * without a flash. Only trusted if `valid`. */
struct shadow {
	uint32_t valid;
	uint8_t px[PANEL_PIXELS];
};

static struct app *apps[MAX_APPS]; /* bottom to top */
static int napps;
static unsigned next_fb;
static char dir[64];
static const struct backend *be;
static struct shadow *shadow;
static uint8_t target[PANEL_PIXELS];
static int awake, want_full, dirty;
static int64_t last_use;
static volatile sig_atomic_t quit;

static void on_signal(int s)
{
	(void)s;
	quit = 1;
}

static int64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static struct app *top(void)
{
	return napps ? apps[napps - 1] : NULL;
}

static void app_send(struct app *a, struct c69_msg *m)
{
	if (a->dead)
		return;
	if (send(a->fd, m, sizeof(*m), MSG_DONTWAIT | MSG_NOSIGNAL) !=
	    sizeof(*m))
		a->dead = 1; /* gone, or not reading its replies */
}

static void send_focus(struct app *a, int on)
{
	struct c69_msg m = { .type = C69_MSG_FOCUS, .status = on };

	if (a && a->fb)
		app_send(a, &m);
}

static void send_done(struct app *a, uint32_t marker, int status)
{
	struct c69_msg m = { .type = C69_MSG_DONE, .marker = marker,
			     .status = status };

	app_send(a, &m);
}

/* ---- grey to black and white ---- */

static const uint8_t bayer[8][8] = {
	{ 0, 32, 8, 40, 2, 34, 10, 42 },   { 48, 16, 56, 24, 50, 18, 58, 26 },
	{ 12, 44, 4, 36, 14, 46, 6, 38 },  { 60, 28, 52, 20, 62, 30, 54, 22 },
	{ 3, 35, 11, 43, 1, 33, 9, 41 },   { 51, 19, 59, 27, 49, 17, 57, 25 },
	{ 15, 47, 7, 39, 13, 45, 5, 37 },  { 63, 31, 55, 23, 61, 29, 53, 21 }
};

static void convert(const uint8_t *fb, int x, int y, int w, int h, int dither)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++) {
			/* Fixed to the glass, so neighbouring updates match.
			 * The ends are clipped to keep near-black and
			 * near-white free of stray dots. */
			int t = dither ? 32 + bayer[j & 7][i & 7] * 3 : 128;
			int p = j * PANEL_W + i;

			target[p] = fb[p] < t;
		}
}

/* ---- panel ---- */

static int solid(int code)
{
	int stride;
	uint32_t *scan = be->scan(&stride);

	scan_encode_solid(scan, stride, code);
	return be->drive(FLASH_FRAMES);
}

static int show(const uint8_t *px)
{
	int stride, ret;
	uint32_t *scan;

	if (!memcmp(shadow->px, px, PANEL_PIXELS))
		return 0;
	scan = be->scan(&stride);
	scan_encode_diff(scan, stride, shadow->px, px);
	ret = be->drive(DRAW_FRAMES);
	if (!ret)
		memcpy(shadow->px, px, PANEL_PIXELS);
	return ret;
}

static int refresh(void)
{
	static const uint8_t white[PANEL_PIXELS];
	int full = want_full || !shadow->valid, known = shadow->valid, ret = 0;

	if (!full && !memcmp(shadow->px, target, PANEL_PIXELS))
		return 0;
	if (!awake) {
		ret = be->wake();
		if (ret)
			return ret;
		awake = 1;
	}
	shadow->valid = 0;
	if (full) {
		/* Whiten first when the content is known, so black pixels do
		 * not take the black flash on top of being black already. */
		if (known)
			ret = show(white);
		if (!ret)
			ret = solid(DRIVE_BLACK);
		if (!ret)
			ret = solid(DRIVE_WHITE);
		if (!ret)
			memset(shadow->px, 0, PANEL_PIXELS);
	}
	if (!ret)
		ret = show(target);
	if (!ret) {
		shadow->valid = 1;
		want_full = 0;
	} else {
		fprintf(stderr, "epdd: refresh failed: %s\n", strerror(-ret));
		be->sleep(); /* start from a clean link next time */
		awake = 0;
	}
	last_use = now_ms();
	return ret;
}

/* ---- apps ---- */

static void app_hello(struct app *a, const struct c69_msg *in)
{
	struct c69_msg m = { .type = C69_MSG_HELLO, .mode = C69_PROTO_VERSION,
			     .w = PANEL_W, .h = PANEL_H, .x = PANEL_W };
	void *map;
	int fd;

	if (a->fb || in->mode != C69_PROTO_VERSION) {
		a->dead = 1;
		return;
	}
	snprintf(a->path, sizeof(a->path), "%s/fb-%u", dir, next_fb++);
	unlink(a->path);
	fd = open(a->path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0660);
	if (fd < 0 || ftruncate(fd, PANEL_PIXELS) < 0) {
		perror("epdd: framebuffer");
		if (fd >= 0)
			close(fd);
		a->dead = 1;
		return;
	}
	map = mmap(NULL, PANEL_PIXELS, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		   0);
	close(fd);
	if (map == MAP_FAILED) {
		a->dead = 1;
		return;
	}
	a->fb = map;
	memset(a->fb, 255, PANEL_PIXELS);
	memcpy(m.path, a->path, sizeof(m.path));
	app_send(a, &m);

	/* Now it goes on top. Nothing is drawn until its first UPDATE. */
	for (int i = 0; i < napps; i++)
		if (apps[i] == a) {
			memmove(&apps[i], &apps[i + 1],
				(napps - i - 1) * sizeof(apps[0]));
			apps[napps - 1] = a;
			break;
		}
	for (int i = napps - 2; i >= 0; i--)
		if (apps[i]->fb) {
			send_focus(apps[i], 0);
			break;
		}
	send_focus(a, 1);
}

static void app_update(struct app *a, const struct c69_msg *m)
{
	int64_t x0 = m->x, y0 = m->y, x1 = x0 + m->w, y1 = y0 + m->h;

	if (!a->fb) {
		a->dead = 1;
		return;
	}
	if (a != top()) {
		send_done(a, m->marker, -EAGAIN);
		return;
	}
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > PANEL_W) x1 = PANEL_W;
	if (y1 > PANEL_H) y1 = PANEL_H;
	if (x0 >= x1 || y0 >= y1 || m->mode > C69_MODE_FULL) {
		send_done(a, m->marker, -EINVAL);
		return;
	}
	convert(a->fb, x0, y0, x1 - x0, y1 - y0,
		m->mode != C69_MODE_FAST && !(m->flags & C69_FLAG_NO_DITHER));
	if (m->mode == C69_MODE_FULL)
		want_full = 1;
	a->pending[a->npending++] = m->marker;
	dirty = 1;
}

static void app_read(struct app *a)
{
	struct c69_msg m;

	while (!a->dead && a->npending < MAX_PENDING) {
		ssize_t n = recv(a->fd, &m, sizeof(m), MSG_DONTWAIT);

		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		if (n != sizeof(m))
			a->dead = 1;
		else if (m.type == C69_MSG_HELLO)
			app_hello(a, &m);
		else if (m.type == C69_MSG_UPDATE)
			app_update(a, &m);
		else
			a->dead = 1;
	}
}

static void app_free(struct app *a)
{
	if (a->fb) {
		munmap(a->fb, PANEL_PIXELS);
		unlink(a->path);
	}
	close(a->fd);
	free(a);
}

static void reap(void)
{
	struct app *before = top();
	int lost_top = 0;

	for (int i = 0; i < napps; i++) {
		struct app *a = apps[i];

		if (!a->dead)
			continue;
		if (a == before && a->fb)
			lost_top = 1;
		memmove(&apps[i], &apps[i + 1],
			(napps - i - 1) * sizeof(apps[0]));
		napps--;
		i--;
		app_free(a);
	}
	if (lost_top && top() && top()->fb) {
		convert(top()->fb, 0, 0, PANEL_W, PANEL_H, 0);
		want_full = 1;
		dirty = 1;
		send_focus(top(), 1);
	}
}

static void app_accept(int lfd)
{
	int fd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	struct app *a;

	if (fd < 0)
		return;
	a = napps < MAX_APPS ? calloc(1, sizeof(*a)) : NULL;
	if (!a) {
		close(fd);
		return;
	}
	a->fd = fd;
	/* Below everything until it says HELLO. */
	memmove(&apps[1], &apps[0], napps * sizeof(apps[0]));
	apps[0] = a;
	napps++;
}

/* ---- setup ---- */

static int listen_on(const char *path)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,
			0);

	if (fd < 0 || strlen(path) >= sizeof(sa.sun_path))
		return -1;
	strcpy(sa.sun_path, path);
	unlink(path);
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
	    chmod(path, 0660) < 0 || listen(fd, MAX_APPS) < 0)
		return -1;
	return fd;
}

static struct shadow *open_shadow(void)
{
	char path[96];
	void *map;
	int fd;

	snprintf(path, sizeof(path), "%s/panel.state", dir);
	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) < 0) {
		fprintf(stderr, "epdd: %s is in use, is epdd running?\n", path);
		return NULL;
	}
	/* fd stays open on purpose: it holds the lock. */
	if (ftruncate(fd, sizeof(struct shadow)) < 0)
		return NULL;
	map = mmap(NULL, sizeof(struct shadow), PROT_READ | PROT_WRITE,
		   MAP_SHARED, fd, 0);
	return map == MAP_FAILED ? NULL : map;
}

int main(int argc, char **argv)
{
	const char *sock = getenv("C69_EPD_SOCK");
	struct sigaction sa = { .sa_handler = on_signal };
	char *slash;
	int lfd;

	be = &backend_drm;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--sim")) {
			be = &backend_sim;
		} else {
			fprintf(stderr, "usage: c69-epdd [--sim]\n");
			return 2;
		}
	}
	if (!sock)
		sock = C69_EPD_SOCK_PATH;
	if (strlen(sock) >= sizeof(dir) || !(slash = strrchr(sock, '/'))) {
		fprintf(stderr, "epdd: bad socket path\n");
		return 2;
	}
	memcpy(dir, sock, slash - sock);
	if (mkdir(dir, 0750) < 0 && errno != EEXIST) {
		perror(dir);
		return 1;
	}
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	shadow = open_shadow();
	if (!shadow || be->init())
		return 1;
	memcpy(target, shadow->px, PANEL_PIXELS);
	lfd = listen_on(sock);
	if (lfd < 0) {
		perror(sock);
		return 1;
	}
	fprintf(stderr, "epdd: ready (%s) on %s\n", be->name, sock);

	while (!quit) {
		struct pollfd p[MAX_APPS + 1];
		int n = napps, timeout = -1;

		p[0] = (struct pollfd){ .fd = lfd, .events = POLLIN };
		for (int i = 0; i < n; i++)
			p[i + 1] = (struct pollfd){ .fd = apps[i]->fd,
						    .events = POLLIN };
		if (awake) {
			int64_t left = last_use + SLEEP_AFTER_MS - now_ms();

			timeout = left > 0 ? (int)left : 0;
		}
		if (poll(p, n + 1, dirty ? 0 : timeout) < 0 && errno != EINTR)
			break;
		if (quit)
			break;

		/* Reading can reorder apps[], so walk a copy. */
		struct app *ready[MAX_APPS];

		for (int i = 0; i < n; i++)
			ready[i] = p[i + 1].revents ? apps[i] : NULL;
		for (int i = 0; i < n; i++)
			if (ready[i])
				app_read(ready[i]);
		reap();
		if (p[0].revents)
			app_accept(lfd);

		if (dirty) {
			int ret = refresh();

			dirty = 0;
			for (int i = 0; i < napps; i++) {
				struct app *a = apps[i];

				for (int k = 0; k < a->npending; k++)
					send_done(a, a->pending[k], ret);
				a->npending = 0;
			}
		} else if (awake && now_ms() - last_use >= SLEEP_AFTER_MS) {
			be->sleep();
			awake = 0;
		}
	}
	if (awake)
		be->sleep();
	unlink(sock);
	while (napps)
		app_free(apps[--napps]);
	return 0;
}
