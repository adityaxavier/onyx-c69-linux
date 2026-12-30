/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FILES_H
#define FILES_H
#include <time.h>

struct entry {
	char name[256];
	int dir;
	unsigned long long size;
	time_t changed;
};

/* Visible files in a folder, folders first. Returns the number, or -1 and
 * errno. The caller frees *list. */
int files_list(const char *dir, struct entry **list);
int files_stat(const char *path, struct entry *e);

/* Changes are only allowed in the person's own files and on an SD card, never
 * in the system. */
int files_can_change(const char *dir);
int files_new_folder(const char *dir, const char *name);
int files_rename(const char *path, const char *name);

enum files_job { JOB_NONE, JOB_COPY, JOB_MOVE, JOB_DELETE };

/* Copying, moving and deleting run in a child process, one at a time. A copy
 * gets its name only once it is complete. */
int files_start(enum files_job job, const char *path, const char *to_dir);
void files_cancel(void);
/* The job that is running and how far it is, 0 to 100. */
enum files_job files_running(int *percent);
/* The job that just ended, once, with its errno (0 = fine). */
enum files_job files_ended(int *error);
#endif
