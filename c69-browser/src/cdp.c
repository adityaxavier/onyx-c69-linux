// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cdp.h"

#define MAX_CALLS 128

static struct { int id, arg; cdp_cb cb; } calls[MAX_CALLS];
static int to = -1, from = -1, next_id;
static pid_t pid;
static cdp_event event_cb;
static char *in;
static size_t in_len, in_cap;

const char *js_str(const cJSON *o, const char *key)
{
	const char *s = cJSON_GetStringValue(
		cJSON_GetObjectItemCaseSensitive(o, key));

	return s ? s : "";
}

double js_num(const cJSON *o, const char *key)
{
	const cJSON *n = cJSON_GetObjectItemCaseSensitive(o, key);

	return cJSON_IsNumber(n) ? n->valuedouble : cJSON_IsTrue(n);
}

cJSON *cdp_params(const char *fmt, ...)
{
	char s[1024];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	return cJSON_Parse(s);
}

static void child(const char *engine, const struct passwd *pw, const char *dir,
		  int rd, int wr)
{
	char profile[300];
	sigset_t none;

	/* Out of the way first: rd or wr may itself be 3 or 4. */
	rd = fcntl(rd, F_DUPFD_CLOEXEC, 10);
	wr = fcntl(wr, F_DUPFD_CLOEXEC, 10);
	if (dup2(rd, 3) < 0 || dup2(wr, 4) < 0)
		_exit(126);
	setpgid(0, 0);
	if (pw && (initgroups(pw->pw_name, pw->pw_gid) || setgid(pw->pw_gid) ||
		   setuid(pw->pw_uid)))
		_exit(126);
	/* After setuid, which clears it. */
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGPIPE, SIG_DFL);
	setenv("HOME", dir, 1);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("XDG_CACHE_HOME");
	if (chdir(dir))
		_exit(126);
	snprintf(profile, sizeof(profile), "--user-data-dir=%s/profile", dir);
	execl(engine, engine, "--remote-debugging-pipe", profile,
	      "--disable-gpu", "--hide-scrollbars", "--mute-audio",
	      "--no-first-run", "--disable-background-networking",
	      "--disable-component-update", "--disable-sync",
	      "--disable-breakpad", "--log-level=3", "--disk-cache-size=52428800",
	      /* What Chromium itself does on phones with this little memory. */
	      "--enable-low-end-device-mode", "--disable-site-isolation-trials",
	      "--renderer-process-limit=2",
	      /* A person is driving, so sites should not be told otherwise. */
	      "--disable-blink-features=AutomationControlled",
	      "about:blank", (char *)NULL);
	_exit(127);
}

int cdp_start(const char *engine, const char *user, const char *dir,
	      cdp_event on_event)
{
	const struct passwd *pw = NULL;
	int a[2], b[2];

	if (geteuid() == 0) {
		/* Chromium's sandbox is off for root, so never run it as root. */
		pw = getpwnam(user);
		if (!pw || pw->pw_uid == 0) {
			fprintf(stderr, "c69-browser: no user %s\n", user);
			return -1;
		}
	}
	if (pipe2(a, O_CLOEXEC))
		return -1;
	if (pipe2(b, O_CLOEXEC)) {
		close(a[0]);
		close(a[1]);
		return -1;
	}
	pid = fork();
	if (pid == 0)
		child(engine, pw, dir, a[0], b[1]);
	close(a[0]);
	close(b[1]);
	to = a[1];
	from = b[0];
	if (pid < 0) {
		pid = 0;
		return -1;
	}
	fcntl(from, F_SETFL, O_NONBLOCK);
	event_cb = on_event;
	return 0;
}

int cdp_fd(void) { return from; }

void cdp_call(const char *session, const char *method, cJSON *params,
	      cdp_cb cb, int arg)
{
	cJSON *m = cJSON_CreateObject();
	char *s;
	size_t n, done = 0;

	cJSON_AddNumberToObject(m, "id", ++next_id);
	cJSON_AddStringToObject(m, "method", method);
	if (session)
		cJSON_AddStringToObject(m, "sessionId", session);
	cJSON_AddItemToObject(m, "params",
			      params ? params : cJSON_CreateObject());
	s = cJSON_PrintUnformatted(m);
	cJSON_Delete(m);
	if (!s)
		return;
	if (cb)
		for (int i = 0; i < MAX_CALLS; i++)
			if (!calls[i].cb) {
				calls[i].id = next_id;
				calls[i].cb = cb;
				calls[i].arg = arg;
				break;
			}
	n = strlen(s) + 1; /* messages end with a zero byte */
	while (done < n) {
		ssize_t w = write(to, s + done, n - done);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			break; /* cdp_read() notices the end */
		done += w;
	}
	free(s);
}

static void message(const char *s)
{
	cJSON *m = cJSON_Parse(s);
	const cJSON *err;
	int id;

	if (!m)
		return;
	id = (int)js_num(m, "id");
	if (!id) {
		event_cb(js_str(m, "method"),
			 cJSON_GetObjectItemCaseSensitive(m, "params"),
			 js_str(m, "sessionId"));
	}
	for (int i = 0; id && i < MAX_CALLS; i++) {
		cdp_cb cb = calls[i].cb;

		if (!cb || calls[i].id != id)
			continue;
		calls[i].cb = NULL;
		err = cJSON_GetObjectItemCaseSensitive(m, "error");
		cb(cJSON_GetObjectItemCaseSensitive(m, "result"),
		   err ? js_str(err, "message") : NULL, calls[i].arg);
		break;
	}
	cJSON_Delete(m);
}

int cdp_read(void)
{
	for (;;) {
		size_t start = 0, scan = in_len;
		ssize_t n;

		if (in_cap - in_len < 65536) {
			char *p = realloc(in, in_cap ? in_cap * 2 : 1 << 18);

			if (!p)
				return -1;
			in = p;
			in_cap = in_cap ? in_cap * 2 : 1 << 18;
		}
		n = read(from, in + in_len, in_cap - in_len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return 0;
		if (n <= 0)
			return -1;
		in_len += n;
		for (; scan < in_len; scan++)
			if (!in[scan]) {
				message(in + start);
				start = scan + 1;
			}
		if (start) {
			memmove(in, in + start, in_len - start);
			in_len -= start;
		}
	}
}

void cdp_stop(void)
{
	struct timespec t = { .tv_nsec = 50000000 };

	if (!pid)
		return;
	cdp_call(NULL, "Browser.close", NULL, NULL, 0);
	for (int i = 0; i < 60; i++) {
		char buf[4096];

		/* Keep the pipe empty, or its last writes could block it. */
		while (read(from, buf, sizeof(buf)) > 0)
			;
		if (waitpid(pid, NULL, WNOHANG) == pid)
			goto gone;
		nanosleep(&t, NULL);
	}
	kill(-pid, SIGKILL);
	waitpid(pid, NULL, 0);
gone:
	kill(-pid, SIGKILL); /* helpers that outlived it, if any */
	pid = 0;
	close(to);
	close(from);
}
