// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sys.h"

#define CONFIG_PATH "/etc/c69/dashboard.conf"

extern char **environ;

int sys_simulated(void)
{
	return getenv("C69_SYSROOT") != NULL;
}

const char *sys_path(const char *path)
{
	static char ring[4][512];
	static int i;
	const char *root = getenv("C69_SYSROOT");

	if (!root)
		return path;
	i = (i + 1) % 4;
	snprintf(ring[i], sizeof(ring[i]), "%s%s", root, path);
	return ring[i];
}

int sys_read(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(sys_path(path), "r");
	size_t n;

	buf[0] = 0;
	if (!f)
		return -1;
	n = fread(buf, 1, len - 1, f);
	fclose(f);
	buf[n] = 0;
	while (n && isspace((unsigned char)buf[n - 1]))
		buf[--n] = 0;
	return n ? 0 : -1;
}

static int read_int(const char *dir, const char *name, int *out)
{
	char path[512], buf[32], *end;
	long v;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (sys_read(path, buf, sizeof(buf)))
		return -1;
	v = strtol(buf, &end, 10);
	if (end == buf)
		return -1;
	*out = (int)v;
	return 0;
}

int sys_run(const char *const argv[])
{
	pid_t pid;
	int st;

	/* Tests can put a program of their own in place of a full path. */
	if (sys_simulated() &&
	    (argv[0][0] != '/' || access(sys_path(argv[0]), X_OK))) {
		printf("run:");
		for (int i = 0; argv[i]; i++)
			printf(" %s", argv[i]);
		printf("\n");
		fflush(stdout);
		return 0;
	}
	if (posix_spawnp(&pid, argv[0][0] == '/' ? sys_path(argv[0]) : argv[0], NULL, NULL, (char *const *)argv,
			 environ))
		return -1;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ---- battery ---- */

/* Rough open-circuit curve of a LiPo cell. The C69 has no fuel gauge driver
 * yet, so without a `capacity` file this is the best there is. */
static int percent_from_voltage(int uv)
{
	static const struct { int mv, pct; } c[] = {
		{ 3500, 0 },  { 3600, 5 },  { 3680, 10 }, { 3740, 20 },
		{ 3770, 30 }, { 3790, 40 }, { 3820, 50 }, { 3870, 60 },
		{ 3920, 70 }, { 3980, 80 }, { 4060, 90 }, { 4170, 100 } };
	int mv = uv / 1000;
	int n = sizeof(c) / sizeof(c[0]);

	if (mv <= c[0].mv)
		return 0;
	for (int i = 1; i < n; i++)
		if (mv < c[i].mv)
			return c[i - 1].pct + (mv - c[i - 1].mv) *
			       (c[i].pct - c[i - 1].pct) /
			       (c[i].mv - c[i - 1].mv);
	return 100;
}

static void read_temps(struct battery *b)
{
	const char *base = "/sys/bus/iio/devices";
	DIR *d = opendir(sys_path(base));
	struct dirent *e;

	if (!d)
		return;
	while ((e = readdir(d))) {
		char dir[384];
		int v;

		if (e->d_name[0] == '.')
			continue;
		snprintf(dir, sizeof(dir), "%s/%s", base, e->d_name);
		if (!read_int(dir, "in_temp_die_temp_input", &v)) {
			b->board_mc = v;
			b->have_board_temp = 1;
		}
		/* Reads about 377 C when nothing is plugged in. */
		if (!read_int(dir, "in_temp_chg_temp_input", &v) &&
		    v < 150000 && b->plugged) {
			b->charger_mc = v;
			b->have_charger_temp = 1;
		}
	}
	closedir(d);
}

void sys_battery(struct battery *b)
{
	const char *base = "/sys/class/power_supply";
	DIR *d = opendir(sys_path(base));
	struct dirent *e;

	memset(b, 0, sizeof(*b));
	b->percent = -1;
	if (!d)
		return;
	/* Whatever supplies are there, rather than one name: a fuel gauge may
	 * be added later, and hardware batches may differ. */
	while ((e = readdir(d))) {
		char dir[384], path[448], st[32];
		int v;

		if (e->d_name[0] == '.')
			continue;
		snprintf(dir, sizeof(dir), "%s/%s", base, e->d_name);
		if (!read_int(dir, "capacity", &v) && v >= 0 && v <= 100) {
			b->percent = v;
			b->present = 1;
		}
		if (!read_int(dir, "voltage_now", &v) && v > 2500000 &&
		    v < 4600000) {
			b->microvolts = v;
			b->present = 1;
		}
		if (!read_int(dir, "online", &v) && v)
			b->plugged = 1;
		snprintf(path, sizeof(path), "%s/status", dir);
		if (!sys_read(path, st, sizeof(st))) {
			if (!strcmp(st, "Charging"))
				b->charging = 1;
			else if (!strcmp(st, "Full"))
				b->full = 1;
		}
	}
	closedir(d);
	if (b->percent < 0 && b->microvolts) {
		b->percent = percent_from_voltage(b->microvolts);
		b->estimated = 1;
	}
	read_temps(b);
}

/* ---- storage ---- */

/* Undoes the \040 style escapes in /proc/mounts. */
static void unescape(char *s)
{
	char *o = s;

	while (*s) {
		if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] &&
		    s[3]) {
			*o++ = (char)((s[1] - '0') * 64 + (s[2] - '0') * 8 +
				      (s[3] - '0'));
			s += 4;
		} else {
			*o++ = *s++;
		}
	}
	*o = 0;
}

static int find_mount(const char *dev, char *out, size_t len)
{
	FILE *f = fopen(sys_path("/proc/mounts"), "r");
	char line[512], d[128], m[256];
	int found = 0;

	if (!f)
		return 0;
	while (!found && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%127s %255s", d, m) == 2 && !strcmp(d, dev)) {
			unescape(m);
			snprintf(out, len, "%s", m);
			found = 1;
		}
	}
	fclose(f);
	return found;
}

static void measure(struct volume *v)
{
	struct statvfs s;

	if (v->mount[0] && !statvfs(sys_path(v->mount), &s)) {
		v->total = (unsigned long long)s.f_blocks * s.f_frsize;
		v->free = (unsigned long long)s.f_bavail * s.f_frsize;
	}
}

/* The kernel may call the root filesystem /dev/root, so go by its number. */
static int is_root(const char *disk, const char *part)
{
	char path[600], num[32], want[32], where[256];
	struct stat st;

	snprintf(path, sizeof(path), "/dev/%s", part);
	if (find_mount(path, where, sizeof(where)) && !strcmp(where, "/"))
		return 1;
	if (sys_simulated() || stat("/", &st))
		return 0;
	snprintf(path, sizeof(path), "/sys/block/%s/%s/dev", disk,
		 strcmp(disk, part) ? part : "");
	snprintf(want, sizeof(want), "%u:%u", major(st.st_dev),
		 minor(st.st_dev));
	return !sys_read(path, num, sizeof(num)) && !strcmp(num, want);
}

static unsigned long long part_bytes(const char *disk, const char *part)
{
	char path[600], num[32];

	snprintf(path, sizeof(path), "/sys/block/%s/%s/size", disk, part);
	return sys_read(path, num, sizeof(num))
		       ? 0 : strtoull(num, NULL, 10) * 512;
}

int sys_volumes(struct volume *v, int max)
{
	DIR *d;
	struct dirent *e;
	int n = 0;

	if (max < 1)
		return 0;
	memset(&v[0], 0, sizeof(v[0]));
	strcpy(v[0].title, "Internal storage");
	strcpy(v[0].mount, "/");
	measure(&v[0]);
	n = 1;

	d = opendir(sys_path("/sys/block"));
	if (!d)
		return n;
	while (n < max && (e = readdir(d))) {
		char path[512], type[16], part[300], pick[300] = "";
		unsigned long long size = 0;
		int system = 0, parts = 0;

		if (strncmp(e->d_name, "mmcblk", 6) || strlen(e->d_name) > 12)
			continue;
		snprintf(path, sizeof(path), "/sys/block/%s/device/type",
			 e->d_name);
		if (sys_read(path, type, sizeof(type)) || strcmp(type, "SD"))
			continue;
		/* The first partition that Linux does not run from. */
		for (int i = 1; i <= 8; i++) {
			unsigned long long s;

			snprintf(part, sizeof(part), "%sp%d", e->d_name, i);
			s = part_bytes(e->d_name, part);
			if (!s)
				continue;
			parts++;
			if (is_root(e->d_name, part)) {
				system = 1;
			} else if (!pick[0]) {
				strcpy(pick, part);
				size = s;
			}
		}
		/* A card without partitions is used whole. */
		if (!parts) {
			size = part_bytes(e->d_name, "");
			system = is_root(e->d_name, e->d_name);
			if (!system)
				snprintf(pick, sizeof(pick), "%s", e->d_name);
		}
		if (system) {
			strcpy(v[0].title, "Linux, on the SD card");
			v[0].with_system = 1;
		}
		if (!pick[0])
			continue;
		memset(&v[n], 0, sizeof(v[n]));
		strcpy(v[n].title, system ? "Files on the SD card" : "SD card");
		snprintf(v[n].device, sizeof(v[n].device), "/dev/%.50s", pick);
		v[n].removable = 1;
		v[n].with_system = system;
		v[n].total = size;
		if (find_mount(v[n].device, v[n].mount, sizeof(v[n].mount)))
			measure(&v[n]);
		n++;
	}
	closedir(d);
	return n;
}

int sys_mount(const struct volume *v)
{
	mkdir(sys_path(SD_MOUNT), 0755);
	return sys_run((const char *const[]){ "mount", "-o",
					      "nosuid,nodev,noexec,noatime",
					      v->device, SD_MOUNT, NULL });
}

int sys_unmount(const struct volume *v)
{
	return sys_run((const char *const[]){ "umount", v->mount, NULL });
}

void sys_human(unsigned long long bytes, char *buf, size_t len)
{
	double g = bytes / 1e9;

	if (g >= 100)
		snprintf(buf, len, "%.0f GB", g);
	else if (g >= 1)
		snprintf(buf, len, "%.1f GB", g);
	else if (bytes >= 1000000)
		snprintf(buf, len, "%.0f MB", bytes / 1e6);
	else
		snprintf(buf, len, "%llu KB", (bytes + 999) / 1000);
}

/* ---- settings ---- */

struct config config = { .clock_24h = 1, .full_every = 8,
			 .reader = "/usr/local/bin/c69-reader",
			 .browser = "/usr/local/bin/c69-browser",
			 .home = "/root" };

void config_load(void)
{
	FILE *f = fopen(sys_path(CONFIG_PATH), "r");
	char line[256];

	if (f) {
		while (fgets(line, sizeof(line), f)) {
			int v;

			line[strcspn(line, "\r\n")] = 0;
			if (sscanf(line, "utc_offset_min=%d", &v) == 1 &&
			    v >= -720 && v <= 840)
				config.utc_offset_min = v;
			else if (sscanf(line, "clock_24h=%d", &v) == 1)
				config.clock_24h = !!v;
			else if (sscanf(line, "full_every=%d", &v) == 1 &&
				 v >= 0 && v <= 100)
				config.full_every = v;
			else if (!strncmp(line, "reader=/", 8))
				snprintf(config.reader, sizeof(config.reader),
					 "%s", line + 7);
			else if (!strncmp(line, "browser=/", 9))
				snprintf(config.browser, sizeof(config.browser),
					 "%s", line + 8);
			else if (!strncmp(line, "home=/", 6))
				snprintf(config.home, sizeof(config.home),
					 "%s", line + 5);
		}
		fclose(f);
	}
	config_apply_timezone();
}

int config_save(void)
{
	char path[512], tmp[520];
	FILE *f;
	int bad;

	mkdir(sys_path("/etc/c69"), 0755);
	snprintf(path, sizeof(path), "%s", sys_path(CONFIG_PATH));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	f = fopen(tmp, "w");
	if (!f)
		return -1;
	fprintf(f, "utc_offset_min=%d\nclock_24h=%d\nfull_every=%d\nreader=%s\n"
		"browser=%s\nhome=%s\n",
		config.utc_offset_min, config.clock_24h, config.full_every,
		config.reader, config.browser, config.home);
	bad = fflush(f) || fsync(fileno(f));
	bad |= fclose(f);
	return bad ? -1 : rename(tmp, path);
}

void config_apply_timezone(void)
{
	int m = config.utc_offset_min, a = abs(m);
	char tz[48];

	/* POSIX counts west as positive. */
	snprintf(tz, sizeof(tz), "<%c%02d%02d>%c%d:%02d", m < 0 ? '-' : '+',
		 a / 60, a % 60, m < 0 ? '+' : '-', a / 60, a % 60);
	setenv("TZ", tz, 1);
	tzset();
}
