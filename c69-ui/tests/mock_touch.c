// SPDX-License-Identifier: GPL-2.0-only
/* LD_PRELOAD stand-in for the touch controller, its driver and GPIO.
 * MOCK_TOUCH: letters d = driver present, s = silent until reset,
 * x = always silent, m = mounted turned by 180 degrees. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define REAL(ret, name, ...) ((ret(*)(__VA_ARGS__))dlsym(RTLD_NEXT, #name))
static int bus = -1, evfd = -1, chip = -1, line = -1, reset_done, tap, step;
/* Corners in the order asked, as the raw sensor sees them. */
static const int raw[4][2] = { { 40, 1040 }, { 50, 30 }, { 1400, 20 },
			       { 1410, 1030 } };

static int mode(char c) { return strchr(getenv("MOCK_TOUCH"), c) != NULL; }
static void at(int i, int *x, int *y)
{
	*x = raw[i][0];
	*y = raw[i][1];
	if (mode('m')) {
		*x = 1447 - *x;
		*y = 1071 - *y;
	}
}

DIR *opendir(const char *p)
{
	if (!strcmp(p, "/sys/class/i2c-dev"))
		return REAL(DIR *, opendir, const char *)(getenv("MOCK_DIR"));
	return REAL(DIR *, opendir, const char *)(p);
}
ssize_t readlink(const char *p, char *b, size_t n)
{
	const char *s = strstr(p, "i2c-1")
		? "../../devices/platform/soc@0/4a88000.i2c/i2c-1/i2c-dev/i2c-1"
		: "../../devices/platform/soc@0/4a84000.i2c/i2c-0/i2c-dev/i2c-0";

	return snprintf(b, n, "%s", s);
}
int open(const char *p, int fl, ...)
{
	if (!strcmp(p, "/dev/i2c-1"))
		return bus = memfd_create("b", 0);
	if (!strcmp(p, "/dev/input/event3") && mode('d'))
		return evfd = memfd_create("e", 0);
	if (!strcmp(p, "/dev/gpiochip0"))
		return chip = memfd_create("g", 0);
	if (!strncmp(p, "/dev/", 5))
		return errno = ENOENT, -1;
	return REAL(int, open, const char *, int, ...)(p, fl, 0);
}
int poll(struct pollfd *p, nfds_t n, int t) { (void)p; (void)t; return n; }
int usleep(useconds_t u) { (void)u; return 0; }

int ioctl(int fd, unsigned long rq, ...)
{
	va_list ap;
	void *a;

	va_start(ap, rq);
	a = va_arg(ap, void *);
	va_end(ap);
	if (fd == bus && rq == I2C_RDWR) {
		struct i2c_msg *m = ((struct i2c_rdwr_ioctl_data *)a)->msgs;
		unsigned char *o = m[1].buf;
		int x, y;

		if (m[0].addr != 8 || mode('x') || (mode('s') && !reset_done))
			return errno = ENXIO, -1;
		switch (m[0].buf[0]) {
		case 0xa3: *o = 0x54; break;
		case 0x9f: *o = 0x36; break;
		case 0xa6: *o = 0x0a; break;
		case 0xa8: *o = 0x11; break;
		case 0:
			memset(o, 0xff, m[1].len);
			o[2] = 0;
			if (step++ % 4 < 2 && tap < 4) {
				at(tap, &x, &y);
				o[2] = 1;
				o[3] = 0x80 | x >> 8;
				o[4] = x;
				o[5] = y >> 8;
				o[6] = y;
			} else if (step % 4 == 3) {
				tap++;
			}
		}
		return 2;
	}
	if (fd == chip && rq == GPIO_GET_CHIPINFO_IOCTL) {
		strcpy(((struct gpiochip_info *)a)->label, "500000.pinctrl");
		((struct gpiochip_info *)a)->lines = 127;
		return 0;
	}
	if (fd == chip && rq == GPIO_GET_LINEHANDLE_IOCTL) {
		struct gpiohandle_request *r = a;

		if (r->lineoffsets[0] != 71 || r->default_values[0])
			abort();
		line = r->fd = memfd_create("l", 0);
		return 0;
	}
	if (fd == line && rq == GPIOHANDLE_SET_LINE_VALUES_IOCTL) {
		reset_done = ((struct gpiohandle_data *)a)->values[0];
		return 0;
	}
	if (fd == evfd && _IOC_TYPE(rq) == 'E') {
		int nr = _IOC_NR(rq);

		if (nr == 0x20 + EV_ABS)
			((unsigned long *)a)[0] |= 3UL << ABS_MT_POSITION_X;
		else if (nr == 0x40 + ABS_MT_POSITION_X)
			((struct input_absinfo *)a)->maximum = 1071;
		else if (nr == 0x40 + ABS_MT_POSITION_Y)
			((struct input_absinfo *)a)->maximum = 1447;
		return 0;
	}
	return errno = ENOTTY, -1;
}
ssize_t read(int fd, void *b, size_t n)
{
	struct input_event *e = b;
	int x, y;

	if (fd != evfd || evfd < 0)
		return REAL(ssize_t, read, int, void *, size_t)(fd, b, n);
	if (tap >= 4 || step == 5)
		return step = 0, -1;
	at(tap, &x, &y); /* then as the kernel turns it */
	memset(e, 0, sizeof(*e));
	e->type = EV_ABS;
	switch (step++) {
	case 0: e->code = ABS_MT_TRACKING_ID; e->value = tap; break;
	case 1: e->code = ABS_MT_POSITION_X; e->value = 1071 - y; break;
	case 2: e->code = ABS_MT_POSITION_Y; e->value = x; break;
	case 3: e->type = EV_SYN; break;
	case 4: e->code = ABS_MT_TRACKING_ID; e->value = -1; tap++; break;
	}
	return sizeof(*e);
}
