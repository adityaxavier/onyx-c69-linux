// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real panel: DRM page flips for the scan, /dev/tps6518x for high voltage.
 *
 * Follows the wake, flip, voltage and sleep order of scripts/eink_dashboard.c
 * in https://github.com/AkzXrated/onyx-c69-linux, which is verified on
 * hardware. In particular the display is slept and woken through fb0/blank
 * with the DRM device closed, because fbdev refuses to blank while another
 * process is DRM master.
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include "panel.h"

#define DRM_PATH "/dev/dri/card0"
#define TPS_PATH "/dev/tps6518x"
#define BLANK_PATH "/sys/class/graphics/fb0/blank"
#define RESYNC_GLOB "/sys/bus/mipi-dsi/devices/*/resync"
#define WAKE_MS 350 /* FPGA start plus the kernel's 200 ms DSI resync */
#define RESYNC_MAX_MS 1500

struct dumb {
	uint32_t handle, fb_id, pitch;
	uint64_t size;
	uint32_t *map;
};

static int drm_fd = -1, tps_fd = -1;
static uint32_t crtc_id, conn_id;
static struct dumb act, idle;

static int fail(const char *what)
{
	int e = errno ? errno : EIO;

	fprintf(stderr, "epdd: %s: %s\n", what, strerror(e));
	return -e;
}

static int blank(const char *val)
{
	int fd = open(BLANK_PATH, O_WRONLY | O_CLOEXEC);
	int ret = 0;

	if (fd < 0)
		return fail(BLANK_PATH);
	if (write(fd, val, 1) != 1)
		ret = fail("fb0/blank");
	close(fd);
	return ret;
}

/*
 * The FPGA sometimes misses the video link at start-up, so newer kernels reset
 * the link twice after every wake. A reset must not land in a refresh, so wait
 * until both are over. The file reads "<link on> <resets since the wake>".
 * If they never come, draw anyway: the picture may still work.
 */
static void wait_for_link(void)
{
	struct timespec t0, t;
	glob_t g;
	long ms = 0;

	if (glob(RESYNC_GLOB, 0, NULL, &g)) {
		usleep(WAKE_MS * 1000);
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (ms < RESYNC_MAX_MS) {
		int on = 0, resets = 0;
		FILE *f = fopen(g.gl_pathv[0], "re");

		if (f) {
			if (fscanf(f, "%d %d", &on, &resets) != 2)
				on = 0;
			fclose(f);
		}
		if (on && resets >= 2)
			break;
		usleep(20000);
		clock_gettime(CLOCK_MONOTONIC, &t);
		ms = (t.tv_sec - t0.tv_sec) * 1000 +
		     (t.tv_nsec - t0.tv_nsec) / 1000000;
	}
	if (ms >= RESYNC_MAX_MS)
		fprintf(stderr, "epdd: the display link was not reset twice\n");
	globfree(&g);
}

static int hv(int on)
{
	return write(tps_fd, on ? "1" : "0", 1) == 1
		       ? 0
		       : fail(on ? "high voltage on" : "high voltage off");
}

static int dumb_create(struct dumb *b)
{
	struct drm_mode_create_dumb cd = {
		.width = SCAN_W, .height = SCAN_H, .bpp = 32 };
	struct drm_mode_fb_cmd2 fb = { .width = SCAN_W, .height = SCAN_H,
				       .pixel_format = DRM_FORMAT_ABGR8888 };
	struct drm_mode_map_dumb md = { 0 };
	void *map;

	if (ioctl(drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0)
		return fail("CREATE_DUMB");
	b->handle = fb.handles[0] = md.handle = cd.handle;
	b->pitch = fb.pitches[0] = cd.pitch;
	b->size = cd.size;
	if (ioctl(drm_fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0)
		return fail("ADDFB2");
	b->fb_id = fb.fb_id;
	if (ioctl(drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0)
		return fail("MAP_DUMB");
	map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd,
		   md.offset);
	if (map == MAP_FAILED)
		return fail("mmap scan buffer");
	b->map = map;
	memset(b->map, 0, b->size);
	return 0;
}

static void dumb_destroy(struct dumb *b)
{
	struct drm_mode_destroy_dumb dd = { .handle = b->handle };

	if (b->map)
		munmap(b->map, b->size);
	if (b->fb_id)
		ioctl(drm_fd, DRM_IOCTL_MODE_RMFB, &b->fb_id);
	if (b->handle)
		ioctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
	memset(b, 0, sizeof(*b));
}

static int find_mode(struct drm_mode_modeinfo *mode)
{
	uint32_t conns[16] = { 0 }, crtcs[16] = { 0 };
	struct drm_mode_modeinfo modes[8];
	struct drm_mode_card_res res = {
		.connector_id_ptr = (uintptr_t)conns, .count_connectors = 16,
		.crtc_id_ptr = (uintptr_t)crtcs, .count_crtcs = 16 };
	struct drm_mode_get_connector c = { 0 };

	if (ioctl(drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
		return fail("GETRESOURCES");
	if (!res.count_connectors || !res.count_crtcs) {
		errno = ENODEV;
		return fail("no display connector");
	}
	crtc_id = crtcs[0];
	c.connector_id = conn_id = conns[0];
	/* Asking with no room for modes is what makes the kernel probe them. */
	if (ioctl(drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
		return fail("GETCONNECTOR");
	c.modes_ptr = (uintptr_t)modes;
	c.count_modes = 8;
	c.count_props = c.count_encoders = 0;
	if (ioctl(drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
		return fail("GETCONNECTOR");
	/* The words are timing for one exact panel. Never put high voltage
	 * behind a mode they were not written for. */
	for (uint32_t i = 0; i < c.count_modes && i < 8; i++) {
		if (modes[i].hdisplay == SCAN_W && modes[i].vdisplay == SCAN_H) {
			*mode = modes[i];
			return 0;
		}
	}
	fprintf(stderr, "epdd: no %dx%d mode: this is not the supported panel, "
			"refusing to drive it\n", SCAN_W, SCAN_H);
	return -ENODEV;
}

static int flip(uint32_t fb_id)
{
	struct drm_mode_crtc_page_flip pf = {
		.fb_id = fb_id, .crtc_id = crtc_id,
		.flags = DRM_MODE_PAGE_FLIP_EVENT };
	struct pollfd p = { .fd = drm_fd, .events = POLLIN };

	if (ioctl(drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) < 0)
		return fail("PAGE_FLIP");
	for (;;) {
		char ev[256] __attribute__((aligned(8)));
		int r = poll(&p, 1, 600);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			if (!r)
				errno = ETIMEDOUT;
			return fail("page flip");
		}
		if (read(drm_fd, ev, sizeof(ev)) >=
			    (ssize_t)sizeof(struct drm_event_vblank) &&
		    ((struct drm_event *)ev)->type == DRM_EVENT_FLIP_COMPLETE)
			return 0;
	}
}

static void drm_sleep(void)
{
	if (tps_fd >= 0) {
		hv(0);
		close(tps_fd); /* the kernel guard also cuts power here */
		tps_fd = -1;
	}
	if (drm_fd >= 0) {
		dumb_destroy(&act);
		dumb_destroy(&idle);
		close(drm_fd);
		drm_fd = -1;
	}
	blank("4");
}

static int drm_wake(void)
{
	struct drm_mode_modeinfo mode;
	struct drm_mode_crtc sc = { 0 };
	int ret;

	ret = blank("0");
	if (ret)
		return ret;
	wait_for_link();

	tps_fd = open(TPS_PATH, O_RDWR | O_CLOEXEC);
	if (tps_fd < 0) {
		ret = fail(TPS_PATH);
		goto err;
	}
	drm_fd = open(DRM_PATH, O_RDWR | O_CLOEXEC);
	if (drm_fd < 0) {
		ret = fail(DRM_PATH);
		goto err;
	}
	if ((ret = find_mode(&mode)) || (ret = dumb_create(&idle)) ||
	    (ret = dumb_create(&act)))
		goto err;

	sc.crtc_id = crtc_id;
	sc.fb_id = idle.fb_id;
	sc.mode = mode;
	sc.mode_valid = 1;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	if (ioctl(drm_fd, DRM_IOCTL_MODE_SETCRTC, &sc) < 0) {
		ret = fail("SETCRTC");
		goto err;
	}
	return 0;
err:
	drm_sleep();
	return ret;
}

static uint32_t *drm_scan(int *stride)
{
	*stride = act.pitch / 4;
	return act.map;
}

static int drm_drive(int frames)
{
	int ret = hv(1), off;

	if (ret)
		return ret;
	for (int i = 0; i < frames && !ret; i++)
		ret = flip(act.fb_id);
	/* Two idle frames so nothing is being driven when the voltage goes. */
	if (!ret)
		ret = flip(idle.fb_id);
	if (!ret)
		ret = flip(idle.fb_id);
	off = hv(0);
	return ret ? ret : off;
}

static int drm_init(void)
{
	if (access(TPS_PATH, F_OK) || access(DRM_PATH, F_OK))
		return fail("needs " TPS_PATH " and " DRM_PATH);
	return 0;
}

const struct backend backend_drm = { "drm", drm_init, drm_wake, drm_scan,
				     drm_drive, drm_sleep };
