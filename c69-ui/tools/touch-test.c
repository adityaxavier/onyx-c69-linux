// SPDX-License-Identifier: GPL-2.0-only
/*
 * c69-touch-test: checks touch over SSH, without needing the screen.
 *
 * Shows whether the controller answers and whether the kernel driver took it,
 * then asks for a tap in each corner and says whether positions match the
 * picture. If there is no driver, it reads the controller directly, so one run
 * tells a wiring, a driver and an orientation problem apart.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define ADDR 0x08
#define BUS_NODE "4a88000"
#define RESET_LINE 71
#define RAW_W 1448 /* the sensor lies on its side */
#define RAW_H 1072
#define TAP_SECONDS 25

static int bus = -1, ev = -1;
static struct input_absinfo ax, ay;

static long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* ---- controller ---- */

static int rd(int reg, unsigned char *out, int n)
{
	unsigned char r = reg;
	struct i2c_msg m[2] = { { ADDR, 0, 1, &r }, { ADDR, I2C_M_RD, n, out } };
	struct i2c_rdwr_ioctl_data d = { m, 2 };

	return ioctl(bus, I2C_RDWR, &d) == 2 ? 0 : -1;
}

static int open_bus(void)
{
	DIR *d = opendir("/sys/class/i2c-dev");
	struct dirent *e;

	while (d && (e = readdir(d))) {
		char path[300], link[512];
		ssize_t n;

		if (strncmp(e->d_name, "i2c-", 4))
			continue;
		snprintf(path, sizeof(path), "/sys/class/i2c-dev/%s", e->d_name);
		n = readlink(path, link, sizeof(link) - 1);
		if (n < 0)
			continue;
		link[n] = 0;
		if (!strstr(link, BUS_NODE))
			continue;
		snprintf(path, sizeof(path), "/dev/%s", e->d_name);
		bus = open(path, O_RDWR);
		printf("I2C bus:            %s\n", path);
		break;
	}
	if (d)
		closedir(d);
	return bus < 0 ? -1 : 0;
}

static int chip_answers(void)
{
	unsigned char h, l, fw, vid;

	if (rd(0xa3, &h, 1) || rd(0x9f, &l, 1) || rd(0xa6, &fw, 1) ||
	    rd(0xa8, &vid, 1))
		return 0;
	printf("Controller:         answers, id 0x%02x%02x, firmware 0x%02x, "
	       "vendor 0x%02x\n", h, l, fw, vid);
	return 1;
}

/* Only used when the controller is silent: a 10 ms reset, active low. */
static int pulse_reset(void)
{
	struct gpiohandle_request r = { .lineoffsets = { RESET_LINE },
					.flags = GPIOHANDLE_REQUEST_OUTPUT,
					.default_values = { 0 }, .lines = 1,
					.consumer_label = "touch-test" };
	struct gpiohandle_data v = { { 1 } };

	for (int i = 0; i < 8; i++) {
		struct gpiochip_info info;
		char path[32];
		int fd, ok;

		snprintf(path, sizeof(path), "/dev/gpiochip%d", i);
		fd = open(path, O_RDWR);
		if (fd < 0)
			continue;
		ok = !ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) &&
		     strstr(info.label, "pinctrl") && info.lines > 100;
		if (ok && ioctl(fd, GPIO_GET_LINEHANDLE_IOCTL, &r) < 0) {
			perror("Reset line");
			ok = 0;
		}
		close(fd);
		if (ok) {
			usleep(10000);
			ioctl(r.fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &v);
			usleep(600000);
			/* r.fd stays open so the line stays high. */
			return 0;
		}
	}
	return -1;
}

/* ---- kernel driver ---- */

static int has(const unsigned long *b, int n)
{
	return (b[n / (8 * sizeof(long))] >> (n % (8 * sizeof(long)))) & 1;
}

static int find_input(void)
{
	for (int i = 0; i < 32; i++) {
		unsigned long abs[ABS_MAX / (8 * sizeof(long)) + 1] = { 0 };
		char path[32], name[80] = "";
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
		if (has(abs, ABS_MT_POSITION_X) && has(abs, ABS_MT_POSITION_Y) &&
		    ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) >= 0 &&
		    ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) >= 0 &&
		    ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
			ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
			printf("Kernel driver:      working, %s \"%s\", "
			       "range %d x %d\n", path, name, ax.maximum + 1,
			       ay.maximum + 1);
			ev = fd;
			return 0;
		}
		close(fd);
	}
	return -1;
}

static void rebind(void)
{
	const char *dir = "/sys/bus/i2c/drivers/edt_ft5x06/bind";
	DIR *d = opendir("/sys/bus/i2c/devices");
	struct dirent *e;

	while (d && (e = readdir(d))) {
		int fd;

		if (!strstr(e->d_name, "-0008"))
			continue;
		fd = open(dir, O_WRONLY);
		if (fd >= 0) {
			if (write(fd, e->d_name, strlen(e->d_name)) < 0)
				printf("Starting the driver again: %s\n",
				       strerror(errno));
			close(fd);
		}
	}
	if (d)
		closedir(d);
	usleep(500000);
}

static void show_irq(const char *when)
{
	FILE *f = fopen("/proc/interrupts", "r");
	char l[400];

	while (f && fgets(l, sizeof(l), f)) {
		if (strstr(l, "-0008") || strstr(l, "ft5452") ||
		    strstr(l, "ft5x06")) {
			long n = 0;
			char *p = strchr(l, ':');

			for (int c = 0; p && c < 4; c++)
				n += strtol(p + (c == 0), &p, 10);
			printf("Interrupts %s: %ld\n", when, n);
		}
	}
	if (f)
		fclose(f);
}

/* ---- taps ---- */

/* One tap as a position from 0 to 1 across and down. 0 on success. */
static int tap_events(double *u, double *v)
{
	static int x, y, slot; /* the kernel only reports changes */
	int down = 0;
	long long end = now_ms() + TAP_SECONDS * 1000;

	while (now_ms() < end) {
		struct pollfd p = { .fd = ev, .events = POLLIN };
		struct input_event e;

		if (poll(&p, 1, 200) <= 0)
			continue;
		while (read(ev, &e, sizeof(e)) == sizeof(e)) {
			if (e.type == EV_ABS && e.code == ABS_MT_SLOT)
				slot = e.value;
			if (slot)
				continue;
			if (e.type == EV_ABS && e.code == ABS_MT_POSITION_X)
				x = e.value;
			if (e.type == EV_ABS && e.code == ABS_MT_POSITION_Y)
				y = e.value;
			if (e.type != EV_ABS || e.code != ABS_MT_TRACKING_ID)
				continue;
			if (e.value >= 0) {
				down = 1;
			} else if (down) {
				*u = (double)(x - ax.minimum) /
				     (ax.maximum - ax.minimum);
				*v = (double)(y - ay.minimum) /
				     (ay.maximum - ay.minimum);
				return 0;
			}
		}
	}
	return -1;
}

/* The same from the controller's registers, turned as touch.dtsi does. */
static int tap_poll(double *u, double *v)
{
	long long end = now_ms() + TAP_SECONDS * 1000;
	int seen = 0;

	while (now_ms() < end) {
		unsigned char b[9];

		usleep(15000);
		if (rd(0, b, sizeof(b)))
			continue;
		if ((b[2] & 15) >= 1 && (b[2] & 15) <= 5) {
			int rx = (b[3] & 15) << 8 | b[4];
			int ry = (b[5] & 15) << 8 | b[6];

			*u = 1 - (double)ry / (RAW_H - 1);
			*v = (double)rx / (RAW_W - 1);
			seen = 1;
		} else if (seen) {
			return 0;
		}
	}
	return -1;
}

static void turn(int t, double u, double v, double *a, double *b)
{
	if (t & 1) { /* swap, then mirror */
		double s = u;

		u = v;
		v = s;
	}
	*a = t & 2 ? 1 - u : u;
	*b = t & 4 ? 1 - v : v;
}

static int corners(void)
{
	static const struct { const char *name; double u, v; } c[] = {
		{ "TOP LEFT", 0, 0 }, { "TOP RIGHT", 1, 0 },
		{ "BOTTOM RIGHT", 1, 1 }, { "BOTTOM LEFT", 0, 1 } };
	double u[4], v[4];
	int fits = -1, n = 0;

	/* Not "buttons at the bottom": what counts is the picture. */
	printf("\nHold the reader so that the picture on its screen is "
	       "upright.\nIf the screen is empty, `c69-epdctl pattern` draws "
	       "an L in the top left corner.\n");
	for (int i = 0; i < 4; i++) {
		printf("Tap the %s corner of the screen (%d s)... ", c[i].name,
		       TAP_SECONDS);
		fflush(stdout);
		if (ev >= 0 ? tap_events(&u[i], &v[i]) : tap_poll(&u[i], &v[i])) {
			printf("nothing arrived\n");
			return 2;
		}
		printf("got %.0f%% across, %.0f%% down\n", u[i] * 100, v[i] * 100);
	}
	for (int t = 0; t < 8; t++) {
		int good = 1;

		for (int i = 0; i < 4; i++) {
			double a, b;

			turn(t, u[i], v[i], &a, &b);
			good &= a > c[i].u - .3 && a < c[i].u + .3 &&
				b > c[i].v - .3 && b < c[i].v + .3;
		}
		if (good) {
			fits = t;
			n++;
		}
	}
	if (n != 1) {
		printf("\nRESULT: touches arrive, but these positions do not "
		       "look like four corners.\n");
		return 3;
	}
	if (fits) {
		printf("\nRESULT: touch works but is turned. Correction:%s%s%s\n",
		       fits & 1 ? " swap" : "", fits & 2 ? " mirror_x" : "",
		       fits & 4 ? " mirror_y" : "");
		return 4;
	}
	return 0;
}

int main(void)
{
	int answers, r;

	if (open_bus()) {
		printf("RESULT: the touch I2C bus (%s) is missing.\n", BUS_NODE);
		return 1;
	}
	answers = chip_answers();
	if (!answers) {
		printf("Controller:         silent, trying a reset\n");
		if (!pulse_reset())
			answers = chip_answers();
	}
	if (find_input()) {
		if (answers) {
			rebind();
			find_input();
		}
	}
	if (ev < 0)
		printf("Kernel driver:      not running\n");
	if (!answers) {
		printf("RESULT: the touch controller does not answer.\n");
		return 1;
	}
	show_irq("before");
	r = corners();
	show_irq("after ");
	if (r == 2)
		printf("\nRESULT: %s\n",
		       ev >= 0 ? "the driver runs but no touch arrived."
			       : "the controller answers but reports no touch.");
	if (!r)
		printf("\nRESULT: %s\n",
		       ev >= 0 ? "touch works and is the right way up."
			       : "the panel works; only the kernel driver is "
				 "missing.");
	return r;
}
