/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * c69_epd.h - protocol between c69-epdd (the only process that touches the
 * E-Ink panel) and the apps that draw on it.
 *
 * Connect a SOCK_SEQPACKET unix socket to $C69_EPD_SOCK or C69_EPD_SOCK_PATH.
 * One message is one packet of exactly sizeof(struct c69_msg) bytes, native
 * (little) endian.
 *
 *   app  -> epdd  HELLO   mode = C69_PROTO_VERSION
 *   epdd -> app   HELLO   w, h = panel size, x = stride, path = framebuffer
 *   app           open(path, O_RDWR), mmap(stride * h, MAP_SHARED)
 *   app  -> epdd  UPDATE  x, y, w, h, mode, flags, marker
 *   epdd -> app   DONE    marker, status (0, or -errno)
 *   epdd -> app   FOCUS   status = 1 on screen, 0 covered by a newer app
 *
 * Framebuffer: 8-bit greyscale, 0 = black, 255 = white, top left origin,
 * portrait. Take the size and stride from HELLO, do not hard-code them.
 *
 * Each app has its own framebuffer. The app that connected last is on screen;
 * when it disconnects, for whatever reason, the one below it is redrawn from
 * its own framebuffer. A covered app may keep drawing: its UPDATEs are
 * answered at once with status -EAGAIN and nothing reaches the panel.
 *
 * Input is not carried here. Apps read evdev themselves, act on it only while
 * they have focus, and discard whatever is queued when they regain it.
 */
#ifndef C69_EPD_H
#define C69_EPD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C69_EPD_SOCK_PATH "/run/c69-epd/display.sock"
#define C69_PROTO_VERSION 1

enum c69_msg_type {
	C69_MSG_HELLO = 1,
	C69_MSG_UPDATE = 2,
	C69_MSG_DONE = 3,
	C69_MSG_FOCUS = 4,
};

enum c69_mode {
	C69_MODE_PARTIAL = 0, /* drive only changed pixels, no flash */
	C69_MODE_FAST = 1,    /* PARTIAL with a plain threshold, for menus */
	C69_MODE_FULL = 2,    /* flash the whole panel, removes ghosting */
};

enum c69_flags {
	C69_FLAG_NO_DITHER = 1, /* plain threshold: best for text */
};

struct c69_msg {
	uint32_t type;
	uint32_t mode;
	uint32_t flags;
	uint32_t marker; /* chosen by the app, returned in DONE */
	int32_t x, y, w, h;
	int32_t status;
	char path[92];
}; /* 128 bytes */

/* ---- libc69epd: the same thing as plain calls, also usable over FFI ---- */

struct c69_epd;

/* NULL and errno on failure. sock may be NULL for the default. */
struct c69_epd *c69_epd_open(const char *sock);
void c69_epd_close(struct c69_epd *e);

uint8_t *c69_epd_fb(struct c69_epd *e);
int c69_epd_width(struct c69_epd *e);
int c69_epd_height(struct c69_epd *e);
int c69_epd_stride(struct c69_epd *e);

/* For poll(): readable when c69_epd_dispatch() has something to do. */
int c69_epd_fd(struct c69_epd *e);
/* Handles queued messages without blocking. -1 if epdd went away. */
int c69_epd_dispatch(struct c69_epd *e);
int c69_epd_has_focus(struct c69_epd *e);

/* Queues a refresh. Returns its marker (> 0), or -1. */
int c69_epd_update(struct c69_epd *e, int x, int y, int w, int h, int mode,
		   int flags);
/* Waits until that refresh is on the panel. Returns its status, 0 = shown,
 * -EAGAIN = covered by another app, -ETIMEDOUT, or -EPIPE. */
int c69_epd_wait(struct c69_epd *e, int marker, int timeout_ms);

#ifdef __cplusplus
}
#endif
#endif
