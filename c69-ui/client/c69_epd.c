// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "c69_epd.h"

#define RING 128

struct c69_epd {
	int fd, w, h, stride, focus, dead;
	uint8_t *fb;
	uint32_t sent, done; /* markers complete in order */
	int status[RING];
};

static int64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

struct c69_epd *c69_epd_open(const char *sock)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	struct c69_msg m = { .type = C69_MSG_HELLO, .mode = C69_PROTO_VERSION };
	struct c69_epd *e = calloc(1, sizeof(*e));
	struct pollfd p;
	int fbfd, err;

	if (!e)
		return NULL;
	if (!sock)
		sock = getenv("C69_EPD_SOCK");
	if (!sock)
		sock = C69_EPD_SOCK_PATH;
	strncpy(sa.sun_path, sock, sizeof(sa.sun_path) - 1);
	e->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (e->fd < 0)
		goto err;
	if (connect(e->fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
	    send(e->fd, &m, sizeof(m), MSG_NOSIGNAL) != sizeof(m))
		goto err;
	/* epdd may be in the middle of a full refresh. */
	p = (struct pollfd){ .fd = e->fd, .events = POLLIN };
	if (poll(&p, 1, 5000) <= 0) {
		errno = ETIMEDOUT;
		goto err;
	}
	if (recv(e->fd, &m, sizeof(m), 0) != sizeof(m) ||
	    m.type != C69_MSG_HELLO || m.w <= 0 || m.h <= 0 || m.x < m.w) {
		errno = EPROTO;
		goto err;
	}
	e->w = m.w;
	e->h = m.h;
	e->stride = m.x;
	m.path[sizeof(m.path) - 1] = 0;
	fbfd = open(m.path, O_RDWR | O_CLOEXEC);
	if (fbfd < 0)
		goto err;
	e->fb = mmap(NULL, (size_t)e->stride * e->h, PROT_READ | PROT_WRITE,
		     MAP_SHARED, fbfd, 0);
	err = errno;
	close(fbfd);
	if (e->fb == MAP_FAILED) {
		errno = err;
		goto err;
	}
	return e;
err:
	err = errno;
	if (e->fd >= 0)
		close(e->fd);
	free(e);
	errno = err;
	return NULL;
}

void c69_epd_close(struct c69_epd *e)
{
	if (!e)
		return;
	munmap(e->fb, (size_t)e->stride * e->h);
	close(e->fd);
	free(e);
}

uint8_t *c69_epd_fb(struct c69_epd *e) { return e->fb; }
int c69_epd_width(struct c69_epd *e) { return e->w; }
int c69_epd_height(struct c69_epd *e) { return e->h; }
int c69_epd_stride(struct c69_epd *e) { return e->stride; }
int c69_epd_fd(struct c69_epd *e) { return e->fd; }
int c69_epd_has_focus(struct c69_epd *e) { return e->focus; }

int c69_epd_dispatch(struct c69_epd *e)
{
	struct c69_msg m;

	while (!e->dead) {
		ssize_t n = recv(e->fd, &m, sizeof(m), MSG_DONTWAIT);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return 0;
		if (n != sizeof(m)) {
			e->dead = 1;
		} else if (m.type == C69_MSG_FOCUS) {
			e->focus = m.status;
		} else if (m.type == C69_MSG_DONE) {
			e->status[m.marker % RING] = m.status;
			e->done = m.marker;
		}
	}
	return -1;
}

int c69_epd_update(struct c69_epd *e, int x, int y, int w, int h, int mode,
		   int flags)
{
	struct c69_msg m = { .type = C69_MSG_UPDATE, .mode = mode,
			     .flags = flags, .x = x, .y = y, .w = w, .h = h };

	if (e->sent == INT32_MAX)
		e->sent = e->done = 0;
	m.marker = e->sent + 1;
	if (e->dead || send(e->fd, &m, sizeof(m), MSG_NOSIGNAL) != sizeof(m))
		return -1;
	return ++e->sent;
}

int c69_epd_wait(struct c69_epd *e, int marker, int timeout_ms)
{
	int64_t end = now_ms() + timeout_ms;

	if (marker <= 0 || (uint32_t)marker > e->sent)
		return -EINVAL;
	for (;;) {
		struct pollfd p = { .fd = e->fd, .events = POLLIN };
		int gone = c69_epd_dispatch(e) < 0;
		int64_t left = end - now_ms();

		if (e->done >= (uint32_t)marker)
			return e->done - marker < RING
				       ? e->status[marker % RING] : 0;
		if (gone)
			return -EPIPE;
		if (left <= 0)
			return -ETIMEDOUT;
		poll(&p, 1, (int)left);
	}
}
