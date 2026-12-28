// SPDX-License-Identifier: GPL-2.0-only
/* What the Files screen does to the disk. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "files.h"
#include "sys.h"

#define MAX_ENTRIES 5000
#define MAX_DEPTH 40
#define PART ".c69-part"
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1
#endif

/* sys_path() returns a shared buffer, so take a copy. */
static const char *real(const char *path, char *buf)
{
	snprintf(buf, PATH_MAX, "%s", sys_path(path));
	return buf;
}

static int join(char *out, const char *dir, const char *name)
{
	int n = snprintf(out, PATH_MAX, "%s%s%s", dir,
			 dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/",
			 name);

	if (n < PATH_MAX)
		return 0;
	errno = ENAMETOOLONG;
	return -1;
}

static int by_name(const void *a, const void *b)
{
	const struct entry *x = a, *y = b;
	int d = y->dir - x->dir;

	if (!d)
		d = strcasecmp(x->name, y->name);
	return d ? d : strcmp(x->name, y->name);
}

int files_list(const char *dir, struct entry **list)
{
	char path[PATH_MAX];
	DIR *d = opendir(real(dir, path));
	struct dirent *e;
	int n = 0, room = 0;

	*list = NULL;
	if (!d)
		return -1;
	while (n < MAX_ENTRIES && (e = readdir(d))) {
		struct stat st;

		if (e->d_name[0] == '.' ||
		    fstatat(dirfd(d), e->d_name, &st, 0) ||
		    !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
			continue;
		if (n == room) {
			struct entry *bigger;

			room = room ? room * 2 : 64;
			bigger = realloc(*list, room * sizeof(**list));
			if (!bigger)
				break;
			*list = bigger;
		}
		memset(&(*list)[n], 0, sizeof(**list));
		snprintf((*list)[n].name, sizeof((*list)[n].name), "%s",
			 e->d_name);
		(*list)[n].dir = S_ISDIR(st.st_mode);
		(*list)[n].size = st.st_size;
		(*list)[n++].changed = st.st_mtime;
	}
	closedir(d);
	if (n)
		qsort(*list, n, sizeof(**list), by_name);
	return n;
}

int files_stat(const char *path, struct entry *e)
{
	const char *slash = strrchr(path, '/');
	struct stat st;

	if (stat(sys_path(path), &st))
		return -1;
	memset(e, 0, sizeof(*e));
	snprintf(e->name, sizeof(e->name), "%s", slash ? slash + 1 : path);
	e->dir = S_ISDIR(st.st_mode);
	e->size = st.st_size;
	e->changed = st.st_mtime;
	return 0;
}

/* ---- changes ---- */

static int inside(const char *path, const char *root)
{
	size_t n = strlen(root);

	return !strncmp(path, root, n) && (!path[n] || path[n] == '/');
}

int files_can_change(const char *dir)
{
	const char *roots[] = { config.home, SD_MOUNT };
	char path[PATH_MAX], at[PATH_MAX], root[PATH_MAX];

	/* Resolved first, so a link cannot lead out of these folders. */
	if (!realpath(real(dir, path), at))
		return 0;
	for (int i = 0; i < 2; i++) {
		if (realpath(real(roots[i], path), root) && inside(at, root) &&
		    strcmp(root, "/"))
			return access(at, W_OK) == 0;
	}
	return 0;
}

static int bad_name(const char *name)
{
	if (name[0] && name[0] != '.' && !strchr(name, '/') &&
	    strlen(name) < 250)
		return 0;
	errno = EINVAL;
	return -1;
}

/* rename() that never replaces anything. */
static int rename_new(const char *from, const char *to)
{
	struct stat st;

	/* A plain syscall, because older musl has no renameat2(). */
	if (!syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to,
		     RENAME_NOREPLACE))
		return 0;
	if (errno != EINVAL && errno != ENOSYS)
		return -1;
	if (!lstat(to, &st)) {
		errno = EEXIST;
		return -1;
	}
	return rename(from, to);
}

int files_new_folder(const char *dir, const char *name)
{
	char d[PATH_MAX], path[PATH_MAX];

	if (bad_name(name) || !files_can_change(dir) ||
	    join(path, real(dir, d), name))
		return -1;
	return mkdir(path, 0755);
}

static int parent_dir(const char *path, char *dir)
{
	char *slash;

	snprintf(dir, PATH_MAX, "%s", path);
	slash = strrchr(dir, '/');
	if (!slash || slash == dir)
		return -1;
	*slash = 0;
	return 0;
}

/* The person's folder and the card themselves stay where they are. */
static int can_change_item(const char *path)
{
	char dir[PATH_MAX];

	if (!parent_dir(path, dir) && files_can_change(dir))
		return 1;
	errno = EPERM;
	return 0;
}

int files_rename(const char *path, const char *name)
{
	char dir[PATH_MAX], from[PATH_MAX], to[PATH_MAX];

	if (bad_name(name) || !can_change_item(path))
		return -1;
	real(path, from);
	parent_dir(from, dir);
	if (join(to, dir, name))
		return -1;
	return rename_new(from, to);
}

/* ---- the child ---- */

static volatile sig_atomic_t stop;
static int report = -1;
static unsigned long long total, copied;

static void on_term(int s)
{
	(void)s;
	stop = 1;
}

static void progress(void)
{
	static int last;
	int p = total ? (int)(copied * 99 / total) : 0;
	unsigned char c = p > 99 ? 99 : p;

	if (p != last && write(report, &c, 1) == 1)
		last = p;
}

/* Calls fn for path and everything in it, contents first, without following
 * links. */
static int walk(const char *path, int depth,
		int (*fn)(const char *path, const struct stat *st))
{
	struct stat st;
	struct dirent *e;
	DIR *d;
	int r = 0;

	if (lstat(path, &st))
		return -1;
	if (S_ISDIR(st.st_mode)) {
		if (depth > MAX_DEPTH) {
			errno = ELOOP;
			return -1;
		}
		d = opendir(path);
		if (!d)
			return -1;
		while (!r && (e = readdir(d))) {
			char *sub;

			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			sub = malloc(PATH_MAX);
			r = !sub || join(sub, path, e->d_name) ||
			    walk(sub, depth + 1, fn) ? -1 : 0;
			free(sub);
		}
		closedir(d);
		if (r)
			return r;
	}
	return fn(path, &st);
}

static int add_size(const char *path, const struct stat *st)
{
	(void)path;
	if (S_ISREG(st->st_mode))
		total += st->st_size;
	return 0;
}

static int remove_one(const char *path, const struct stat *st)
{
	if (stop) {
		errno = EINTR;
		return -1;
	}
	return S_ISDIR(st->st_mode) ? rmdir(path) : unlink(path);
}

static int copy_file(const char *from, const char *to, const struct stat *st)
{
	static char buf[1 << 17];
	struct timespec times[2] = { st->st_atim, st->st_mtim };
	int in = open(from, O_RDONLY | O_NOFOLLOW), out, e;
	ssize_t n = -1;

	if (in < 0)
		return -1;
	out = open(to, O_WRONLY | O_CREAT | O_EXCL, st->st_mode & 0777);
	if (out < 0) {
		e = errno;
		close(in);
		errno = e;
		return -1;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		for (ssize_t done = 0, w; done < n; done += w) {
			w = write(out, buf + done, n - done);
			if (w < 0 || stop) {
				if (w >= 0)
					errno = EINTR;
				n = -1;
				goto end;
			}
		}
		copied += n;
		progress();
	}
	futimens(out, times);
	if (!n && fsync(out))
		n = -1;
end:
	e = errno;
	close(in);
	if (close(out) && !n) {
		e = errno;
		n = -1;
	}
	errno = e;
	return n ? -1 : 0;
}

static int copy_tree(const char *from, const char *to, int depth)
{
	char *a, *b;
	struct stat st;
	struct dirent *e;
	DIR *d;
	int r = 0;

	if (lstat(from, &st))
		return -1;
	if (S_ISREG(st.st_mode))
		return copy_file(from, to, &st);
	if (S_ISLNK(st.st_mode)) {
		char link[PATH_MAX];
		ssize_t n = readlink(from, link, sizeof(link) - 1);

		if (n < 0)
			return -1;
		link[n] = 0;
		return symlink(link, to);
	}
	if (!S_ISDIR(st.st_mode))
		return 0; /* sockets and the like */
	if (depth > MAX_DEPTH) {
		errno = ELOOP;
		return -1;
	}
	if (mkdir(to, 0755) || !(d = opendir(from)))
		return -1;
	a = malloc(PATH_MAX);
	b = malloc(PATH_MAX);
	while (!r && (e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		r = !a || !b || join(a, from, e->d_name) ||
		    join(b, to, e->d_name) || copy_tree(a, b, depth + 1)
			    ? -1 : 0;
	}
	free(a);
	free(b);
	closedir(d);
	return r;
}

/* "Book.epub" to "Book (2).epub", until the name is free. */
static int place(const char *part, const char *dir, const char *name)
{
	const char *dot = strrchr(name, '.');
	int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
	char to[PATH_MAX], next[300];

	for (int i = 1; i < 100; i++) {
		if (i == 1)
			snprintf(next, sizeof(next), "%s", name);
		else
			snprintf(next, sizeof(next), "%.*s (%d)%s", stem, name,
				 i, name + stem);
		if (join(to, dir, next))
			return -1;
		if (!rename_new(part, to))
			return 0;
		if (errno != EEXIST && errno != ENOTEMPTY)
			return -1;
	}
	return -1;
}

static int work(enum files_job job, const char *from, const char *dir)
{
	const char *name = strrchr(from, '/') + 1;
	char part[PATH_MAX];
	int e;

	if (job == JOB_DELETE)
		return walk(from, 0, remove_one);
	if (job == JOB_MOVE) {
		if (!place(from, dir, name))
			return 0;
		if (errno != EXDEV)
			return -1;
	}
	if (join(part, dir, PART))
		return -1;
	walk(part, 0, remove_one); /* left by a power cut */
	if (walk(from, 0, add_size))
		return -1;
	if (copy_tree(from, part, 0) || place(part, dir, name)) {
		e = errno;
		stop = 0;
		walk(part, 0, remove_one);
		errno = e;
		return -1;
	}
	sync();
	return job == JOB_MOVE ? walk(from, 0, remove_one) : 0;
}

/* ---- the parent ---- */

static enum files_job running;
static pid_t child;
static int from_child = -1, percent;

int files_start(enum files_job job, const char *path, const char *to_dir)
{
	char from[PATH_MAX], dir[PATH_MAX] = "", a[PATH_MAX], b[PATH_MAX];
	int p[2];

	if (running) {
		errno = EBUSY;
		return -1;
	}
	real(path, from);
	if (job != JOB_COPY && !can_change_item(path))
		return -1;
	if (job != JOB_DELETE) {
		if (!files_can_change(to_dir)) {
			errno = EPERM;
			return -1;
		}
		real(to_dir, dir);
		if (!realpath(from, a) || !realpath(dir, b))
			return -1;
		if (inside(b, a)) { /* a folder into itself */
			errno = EINVAL;
			return -1;
		}
		*strrchr(a, '/') = 0;
		if (job == JOB_MOVE && !strcmp(a, b)) {
			errno = EEXIST; /* it is there already */
			return -1;
		}
	}
	if (pipe2(p, O_CLOEXEC | O_NONBLOCK))
		return -1;
	child = fork();
	if (child < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (!child) {
		struct sigaction sa = { .sa_handler = on_term };

		sigaction(SIGTERM, &sa, NULL);
		signal(SIGCHLD, SIG_DFL);
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		/* Keep only the pipe: the display must notice if the
		 * dashboard goes away. */
		report = dup2(p[1], 3);
		for (int fd = 4; fd < 256; fd++)
			close(fd);
		_exit(work(job, from, dir) ? (errno ? errno & 127 : EIO) : 0);
	}
	close(p[1]);
	from_child = p[0];
	percent = 0;
	running = job;
	return 0;
}

void files_cancel(void)
{
	if (running)
		kill(child, SIGTERM);
}

enum files_job files_running(int *done)
{
	unsigned char c;

	while (running && read(from_child, &c, 1) == 1)
		percent = c;
	if (done)
		*done = percent;
	return running;
}

enum files_job files_ended(int *error)
{
	enum files_job job = running;
	int st;

	if (!running || waitpid(child, &st, WNOHANG) != child)
		return JOB_NONE;
	close(from_child);
	running = JOB_NONE;
	*error = WIFEXITED(st) ? WEXITSTATUS(st) : EINTR;
	return job;
}
