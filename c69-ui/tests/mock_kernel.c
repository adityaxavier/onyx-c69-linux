// SPDX-License-Identifier: GPL-2.0-only
/*
 * LD_PRELOAD stand-in for DRM, /dev/tps6518x and fb0/blank. Logs what
 * backend_drm.c does to $MOCK_LOG so test_drm.py can check the order: the
 * panel can be damaged by high voltage at the wrong moment.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static int drm = -1, tps = -1, blank = -1, flips;
static uint32_t *mem[3];
static uint32_t nbuf;

static void logf_(const char *f, ...)
{
	static FILE *l;
	va_list ap;

	if (!l)
		l = fopen(getenv("MOCK_LOG"), "a");
	va_start(ap, f);
	vfprintf(l, f, ap);
	va_end(ap);
	fputc('\n', l);
	fflush(l);
}

#define REAL(ret, name, ...) ((ret(*)(__VA_ARGS__))dlsym(RTLD_NEXT, #name))

/* MOCK_RESYNC: the kernel's second link reset comes this many ms after a
 * wake. Voltage before that, or before the 1.5 s limit, is logged as EARLY. */
static long long woke;

static long long since_wake(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000 - woke;
}

static int resets(void)
{
	return since_wake() >= atoi(getenv("MOCK_RESYNC")) ? 2
	       : since_wake() >= 200			   ? 1 : 0;
}

int glob(const char *p, int fl, int (*err)(const char *, int), glob_t *g)
{
	static char *path[] = { "/tmp/mock-resync", NULL };

	(void)p; (void)fl; (void)err;
	if (!getenv("MOCK_RESYNC"))
		return GLOB_NOMATCH;
	g->gl_pathc = 1;
	g->gl_pathv = path;
	return 0;
}
void globfree(glob_t *g) { (void)g; }

FILE *fopen(const char *p, const char *m)
{
	static char s[16];

	if (strcmp(p, "/tmp/mock-resync"))
		return REAL(FILE *, fopen, const char *, const char *)(p, m);
	snprintf(s, sizeof(s), "1 %d\n", resets());
	return fmemopen(s, strlen(s), "r");
}

int access(const char *p, int m)
{
	return strncmp(p, "/dev/", 5) ? REAL(int, access, const char *, int)(p, m)
				      : 0;
}

int open(const char *p, int fl, ...)
{
	va_list ap;
	int mode;

	va_start(ap, fl);
	mode = va_arg(ap, int);
	va_end(ap);
	if (!strcmp(p, "/dev/dri/card0")) {
		logf_("drm open");
		nbuf = 0;
		drm = memfd_create("drm", 0);
		return ftruncate(drm, 3 << 21) ? -1 : drm;
	}
	if (!strcmp(p, "/dev/tps6518x"))
		return logf_("tps open"), tps = memfd_create("tps", 0);
	if (!strcmp(p, "/sys/class/graphics/fb0/blank"))
		return blank = memfd_create("blank", 0);
	return REAL(int, open, const char *, int, ...)(p, fl, mode);
}

int close(int fd)
{
	if (fd >= 0 && fd == drm) {
		logf_("drm close");
		drm = -1;
	} else if (fd >= 0 && fd == tps) {
		logf_("tps close");
		tps = -1;
	} else if (fd == blank) {
		blank = -1;
	}
	return REAL(int, close, int)(fd);
}

ssize_t write(int fd, const void *b, size_t n)
{
	if (fd >= 0 && fd == tps) {
		logf_("hv %c%s", *(const char *)b,
		      *(const char *)b == '1' && getenv("MOCK_RESYNC") &&
				      resets() < 2 && since_wake() < 1500
			      ? " EARLY" : "");
		return n;
	}
	if (fd >= 0 && fd == blank) {
		if (*(const char *)b == '0') {
			woke = 0;
			woke = since_wake();
		}
		logf_("blank %c%s", *(const char *)b,
		      drm >= 0 ? " WHILE DRM OPEN" : "");
		return n;
	}
	return REAL(ssize_t, write, int, const void *, size_t)(fd, b, n);
}

ssize_t read(int fd, void *b, size_t n)
{
	if (fd >= 0 && fd == drm) {
		struct drm_event_vblank e = { .base = {
			DRM_EVENT_FLIP_COMPLETE, sizeof(e) } };
		memcpy(b, &e, sizeof(e));
		return sizeof(e);
	}
	return REAL(ssize_t, read, int, void *, size_t)(fd, b, n);
}

int ioctl(int fd, unsigned long req, ...)
{
	va_list ap;
	void *a;

	va_start(ap, req);
	a = va_arg(ap, void *);
	va_end(ap);
	if (fd != drm)
		return REAL(int, ioctl, int, unsigned long, ...)(fd, req, a);
	switch (req) {
	case DRM_IOCTL_MODE_GETRESOURCES: {
		struct drm_mode_card_res *r = a;

		*(uint32_t *)(uintptr_t)r->connector_id_ptr = 31;
		*(uint32_t *)(uintptr_t)r->crtc_id_ptr = 41;
		r->count_connectors = r->count_crtcs = 1;
		return 0;
	}
	case DRM_IOCTL_MODE_GETCONNECTOR: {
		struct drm_mode_get_connector *c = a;
		static int probed;

		if (!c->count_modes)
			probed = 1;
		else if (probed)
			*(struct drm_mode_modeinfo *)(uintptr_t)c->modes_ptr =
				(struct drm_mode_modeinfo){
					.hdisplay = getenv("MOCK_WIDE") ? 401
									: 301,
					.vdisplay = 769 };
		c->count_modes = probed;
		return 0;
	}
	case DRM_IOCTL_MODE_CREATE_DUMB: {
		struct drm_mode_create_dumb *d = a;

		d->handle = ++nbuf;
		d->pitch = 1280;
		d->size = 1280 * d->height;
		return 0;
	}
	case DRM_IOCTL_MODE_ADDFB2:
		((struct drm_mode_fb_cmd2 *)a)->fb_id =
			((struct drm_mode_fb_cmd2 *)a)->handles[0] + 100;
		return 0;
	case DRM_IOCTL_MODE_MAP_DUMB: {
		struct drm_mode_map_dumb *m = a;

		m->offset = (uint64_t)m->handle << 20;
		mem[m->handle] = mmap(NULL, 1 << 20, PROT_READ, MAP_SHARED, drm,
				      m->offset);
		return 0;
	}
	case DRM_IOCTL_MODE_SETCRTC:
		logf_("setcrtc fb%u", ((struct drm_mode_crtc *)a)->fb_id);
		return 0;
	case DRM_IOCTL_MODE_PAGE_FLIP: {
		uint32_t fb = ((struct drm_mode_crtc_page_flip *)a)->fb_id;
		uint32_t *m = mem[fb - 100];
		int lit = 0;

		for (int i = 0; i < 320 * 769; i++)
			lit |= m[i] != 0;
		flips++;
		if (getenv("MOCK_FLIP_FAIL") &&
		    flips == atoi(getenv("MOCK_FLIP_FAIL"))) {
			errno = EBUSY;
			logf_("flip fails");
			return -1;
		}
		logf_("flip %s", lit ? "drive" : "idle");
		return 0;
	}
	default:
		return 0; /* RMFB, DESTROY_DUMB */
	}
}
