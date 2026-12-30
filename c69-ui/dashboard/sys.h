/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SYS_H
#define SYS_H
#include <stddef.h>

/* Every path goes through $C69_SYSROOT, so tests can supply their own files.
 * When it is set, commands are printed instead of run. */
const char *sys_path(const char *path);
int sys_simulated(void);
int sys_read(const char *path, char *buf, size_t len);
/* Switches the next start between Linux and Android. Only there if Linux sits
 * in the recovery partition. */
#define BOOT_TOOL "/usr/local/sbin/c69-boot"
/* Runs a program without a shell. Returns its exit status, or -1. */
int sys_run(const char *const argv[]);

struct battery {
	int present;
	int percent;      /* -1 unknown */
	int estimated;    /* percent is from voltage, not from a fuel gauge */
	int microvolts;   /* 0 unknown */
	int plugged;
	int charging;
	int full;
	int charger_mc;   /* millidegrees, valid if have_charger_temp */
	int have_charger_temp;
	int board_mc;
	int have_board_temp;
};
void sys_battery(struct battery *b);

#define SD_MOUNT "/mnt/sd"

struct volume {
	char title[48];
	char device[64];
	char mount[256];  /* empty if not mounted */
	int removable;
	int with_system;  /* Linux runs from this card, so it stays in */
	unsigned long long total, free;
};
int sys_volumes(struct volume *v, int max);
int sys_mount(const struct volume *v);
int sys_unmount(const struct volume *v);

void sys_human(unsigned long long bytes, char *buf, size_t len);

struct config {
	int utc_offset_min;
	int clock_24h;
	int full_every;   /* screens between full refreshes, 0 = never */
	char reader[256];
	char browser[256];
	char home[256];   /* the person's own files */
};
extern struct config config;
void config_load(void);
int config_save(void);
void config_apply_timezone(void);
#endif
