// SPDX-License-Identifier: GPL-2.0-only
/* Talks to wpa_supplicant over its control socket. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "sys.h"
#include "wifi.h"

#define CONNECT_SECONDS 30

static int ctrl_fd = -1;
static char ifname[IFNAMSIZ];

int wifi_not_saved;
static int try_id = -1, try_is_new;
static time_t try_start;

static time_t mono(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

static int ctrl_open(void)
{
	const char *dirs[] = { "/run/wpa_supplicant",
			       "/var/run/wpa_supplicant" };
	struct sockaddr_un me = { .sun_family = AF_UNIX };

	if (ctrl_fd >= 0)
		return 0;
	for (int i = 0; i < 2; i++) {
		DIR *d = opendir(sys_path(dirs[i]));
		struct dirent *e;

		while (d && (e = readdir(d))) {
			struct sockaddr_un to = { .sun_family = AF_UNIX };

			if (e->d_name[0] == '.' ||
			    !strncmp(e->d_name, "p2p", 3) ||
			    strlen(e->d_name) >= IFNAMSIZ)
				continue;
			snprintf(to.sun_path, sizeof(to.sun_path), "%s/%.15s",
				 sys_path(dirs[i]), e->d_name);
			ctrl_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
			/* An unnamed bind gets an abstract address that the
			 * kernel cleans up. */
			if (ctrl_fd >= 0 &&
			    !bind(ctrl_fd, (void *)&me, sizeof(sa_family_t)) &&
			    !connect(ctrl_fd, (void *)&to, sizeof(to))) {
				strcpy(ifname, e->d_name);
				closedir(d);
				return 0;
			}
			if (ctrl_fd >= 0)
				close(ctrl_fd);
			ctrl_fd = -1;
		}
		if (d)
			closedir(d);
	}
	return -1;
}

static int request(const char *cmd, char *out, size_t len)
{
	struct pollfd p;
	char drain[64];
	ssize_t n;

	out[0] = 0;
	if (ctrl_open())
		return -1;
	while (recv(ctrl_fd, drain, sizeof(drain), MSG_DONTWAIT) >= 0)
		; /* a late answer to a request that timed out */
	if (send(ctrl_fd, cmd, strlen(cmd), 0) < 0)
		goto lost;
	p = (struct pollfd){ .fd = ctrl_fd, .events = POLLIN };
	do /* an app or a file job ending interrupts this */
		n = poll(&p, 1, 2000);
	while (n < 0 && errno == EINTR);
	if (n <= 0)
		goto lost;
	n = recv(ctrl_fd, out, len - 1, 0);
	if (n < 0)
		goto lost;
	out[n] = 0;
	return 0;
lost:
	close(ctrl_fd);
	ctrl_fd = -1;
	out[0] = 0;
	return -1;
}

static int ok(const char *cmd)
{
	char r[64];

	return !request(cmd, r, sizeof(r)) && !strncmp(r, "OK", 2) ? 0 : -1;
}

static int okf(const char *fmt, int id)
{
	char cmd[96];

	snprintf(cmd, sizeof(cmd), fmt, id);
	return ok(cmd);
}

const char *wifi_ifname(void)
{
	ctrl_open();
	return ifname[0] ? ifname : "wlan0";
}

/* wpa_supplicant prints odd bytes in names as \xNN, \n, \\ and so on. */
static int ssid_decode(const char *s, unsigned char *out)
{
	int n = 0;

	while (*s && n < 32) {
		unsigned v;

		if (*s != '\\') {
			out[n++] = *s++;
			continue;
		}
		s++;
		if (*s == 'x' && sscanf(s + 1, "%2x", &v) == 1) {
			out[n++] = v;
			s += 3;
		} else if (*s) {
			char c = *s++;

			out[n++] = c == 'n' ? '\n' : c == 'r' ? '\r'
				 : c == 't' ? '\t' : c == 'e' ? 27 : c;
		}
	}
	return n;
}

static void ssid_name(const unsigned char *ssid, int len, char *out)
{
	int o = 0;

	for (int i = 0; i < len;) {
		int c = ssid[i], follow = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1
			: (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
		int good = follow >= 0 && i + follow < len && c >= 32 &&
			   c != 127;

		for (int k = 1; good && k <= follow; k++)
			good = (ssid[i + k] & 0xc0) == 0x80;
		if (!good) {
			out[o++] = '?';
			i++;
			continue;
		}
		for (int k = 0; k <= follow; k++)
			out[o++] = ssid[i++];
	}
	out[o] = 0;
}

static void find_ip(char *out, size_t len)
{
	struct ifaddrs *all, *a;

	out[0] = 0;
	if (getifaddrs(&all))
		return;
	for (a = all; a; a = a->ifa_next)
		if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET &&
		    !strcmp(a->ifa_name, wifi_ifname()))
			inet_ntop(AF_INET,
				  &((struct sockaddr_in *)a->ifa_addr)->sin_addr,
				  out, len);
	freeifaddrs(all);
}

void wifi_status(struct wifi_status *s)
{
	char r[4096], *save, *l;

	memset(s, 0, sizeof(*s));
	s->current_id = -1;
	if (request("STATUS", r, sizeof(r)))
		return;
	s->available = 1;
	for (l = strtok_r(r, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "ssid=", 5)) {
			unsigned char raw[32];
			int n = ssid_decode(l + 5, raw);

			ssid_name(raw, n, s->name);
		} else if (!strncmp(l, "id=", 3)) {
			s->current_id = atoi(l + 3);
		} else if (!strncmp(l, "freq=", 5)) {
			s->freq = atoi(l + 5);
		} else if (!strncmp(l, "ip_address=", 11)) {
			snprintf(s->ip, sizeof(s->ip), "%s", l + 11);
		} else if (!strncmp(l, "wpa_state=", 10)) {
			const char *v = l + 10;

			s->connected = !strcmp(v, "COMPLETED");
			s->connecting = !strcmp(v, "ASSOCIATING") ||
					!strcmp(v, "ASSOCIATED") ||
					!strcmp(v, "AUTHENTICATING") ||
					!strcmp(v, "4WAY_HANDSHAKE") ||
					!strcmp(v, "GROUP_HANDSHAKE");
		}
	}
	if (!s->connected)
		return;
	if (!s->ip[0])
		find_ip(s->ip, sizeof(s->ip));
	if (!request("SIGNAL_POLL", r, sizeof(r)) && (l = strstr(r, "RSSI=")))
		s->dbm = atoi(l + 5);
}

int wifi_scan(void)
{
	return ok("SCAN");
}

struct saved { int id; unsigned char ssid[32]; int len; int bad; };

static int saved_networks(struct saved *s, int max)
{
	static char r[16384];
	char *save, *l;
	int n = 0;

	if (request("LIST_NETWORKS", r, sizeof(r)))
		return 0;
	strtok_r(r, "\n", &save); /* header */
	while (n < max && (l = strtok_r(NULL, "\n", &save))) {
		char *ssid = strchr(l, '\t'), *bssid, *flags;

		if (!ssid)
			continue;
		*ssid++ = 0;
		bssid = strchr(ssid, '\t');
		flags = bssid ? strchr(bssid + 1, '\t') : NULL;
		if (bssid)
			*bssid = 0;
		s[n].id = atoi(l);
		s[n].len = ssid_decode(ssid, s[n].ssid);
		s[n].bad = flags && strstr(flags, "TEMP-DISABLED");
		n++;
	}
	return n;
}

static int by_signal(const void *a, const void *b)
{
	const struct wifi_net *x = a, *y = b;

	return y->dbm - x->dbm;
}

int wifi_networks(struct wifi_net *out, int max)
{
	static char r[65536];
	struct saved s[64];
	int ns = saved_networks(s, 64), n = 0;
	char *save, *l;

	if (request("SCAN_RESULTS", r, sizeof(r)))
		return 0;
	strtok_r(r, "\n", &save); /* header */
	while ((l = strtok_r(NULL, "\n", &save))) {
		char *f[5], *p = l;
		struct wifi_net w = { .saved_id = -1 };
		int i, k;

		for (i = 0; i < 5; i++) {
			f[i] = p;
			p = p ? strchr(p, '\t') : NULL;
			if (p)
				*p++ = 0;
		}
		if (!f[4])
			continue;
		w.ssid_len = ssid_decode(f[4], w.ssid);
		for (k = 0; k < w.ssid_len && !w.ssid[k]; k++)
			;
		if (k == w.ssid_len)
			continue; /* hidden */
		ssid_name(w.ssid, w.ssid_len, w.name);
		w.dbm = atoi(f[2]);
		if (strstr(f[3], "PSK"))
			w.sec = SEC_PSK;
		else if (strstr(f[3], "SAE"))
			w.sec = SEC_SAE;
		else if (strstr(f[3], "WPA") || strstr(f[3], "WEP") ||
			 strstr(f[3], "EAP") || strstr(f[3], "RSN") ||
			 strstr(f[3], "OWE"))
			w.sec = SEC_UNSUPPORTED;
		for (i = 0; i < ns; i++)
			if (s[i].len == w.ssid_len &&
			    !memcmp(s[i].ssid, w.ssid, w.ssid_len))
				w.saved_id = s[i].id;
		for (i = 0; i < n; i++)
			if (out[i].ssid_len == w.ssid_len &&
			    !memcmp(out[i].ssid, w.ssid, w.ssid_len))
				break;
		if (i < n) {
			if (w.dbm > out[i].dbm)
				out[i] = w;
		} else if (n < max) {
			out[n++] = w;
		}
	}
	qsort(out, n, sizeof(out[0]), by_signal);
	return n;
}

int wifi_connect(const struct wifi_net *w, const char *pass)
{
	char cmd[256], r[64], hex[65];
	int id = w->saved_id, bad = 0;

	/* These end up inside a quoted string on one line. */
	if (pass && (strlen(pass) < 8 || strlen(pass) > 63 ||
		     strpbrk(pass, "\r\n")))
		return -1;
	try_id = -1;
	try_is_new = id < 0;
	if (id < 0) {
		if (request("ADD_NETWORK", r, sizeof(r)) ||
		    sscanf(r, "%d", &id) != 1)
			return -1;
		for (int i = 0; i < w->ssid_len; i++)
			sprintf(hex + 2 * i, "%02x", w->ssid[i]);
		snprintf(cmd, sizeof(cmd), "SET_NETWORK %d ssid %s", id, hex);
		bad |= ok(cmd);
	}
	if (pass) {
		/* sae_password takes any length; psk is what WPA2 reads. */
		snprintf(cmd, sizeof(cmd), "SET_NETWORK %d psk \"%s\"", id,
			 pass);
		bad |= ok(cmd);
		if (w->sec == SEC_SAE) {
			bad |= okf("SET_NETWORK %d key_mgmt SAE", id);
			bad |= okf("SET_NETWORK %d ieee80211w 2", id);
		}
	} else if (w->sec == SEC_OPEN && try_is_new) {
		bad |= okf("SET_NETWORK %d key_mgmt NONE", id);
	}
	if (!bad)
		bad = okf("SELECT_NETWORK %d", id);
	if (bad) {
		if (try_is_new)
			okf("REMOVE_NETWORK %d", id);
		return -1;
	}
	try_id = id;
	try_start = mono();
	return 0;
}

/* udhcpc does not notice that the network changed under it. */
static void renew_address(void)
{
	char buf[32], path[64], comm[32];
	int pid;

	if (sys_simulated())
		return;
	if (!sys_read("/run/udhcpc.pid", buf, sizeof(buf)) &&
	    (pid = atoi(buf)) > 1) {
		snprintf(path, sizeof(path), "/proc/%d/comm", pid);
		if (!sys_read(path, comm, sizeof(comm)) &&
		    (!strcmp(comm, "udhcpc") || !strcmp(comm, "busybox"))) {
			kill(pid, SIGUSR2);
			usleep(100000);
			kill(pid, SIGUSR1);
			return;
		}
	}
	sys_run((const char *const[]){ "udhcpc", "-b", "-i", wifi_ifname(),
				       "-p", "/run/udhcpc.pid", NULL });
}

enum wifi_try wifi_connect_poll(void)
{
	struct wifi_status st;
	struct saved s[64];
	int n, bad = 0, id = try_id;

	if (id < 0)
		return TRY_IDLE;
	wifi_status(&st);
	if (st.connected && st.current_id == id) {
		try_id = -1;
		/* SELECT_NETWORK turned the others off; let roaming resume. */
		ok("ENABLE_NETWORK all");
		wifi_not_saved = ok("SAVE_CONFIG") != 0;
		renew_address();
		return TRY_OK;
	}
	n = saved_networks(s, 64);
	for (int i = 0; i < n; i++)
		if (s[i].id == id)
			bad = s[i].bad;
	if (!bad && mono() - try_start < CONNECT_SECONDS)
		return TRY_BUSY;
	try_id = -1;
	if (try_is_new)
		okf("REMOVE_NETWORK %d", id);
	ok("ENABLE_NETWORK all"); /* go back to what worked before */
	ok("RECONNECT");
	return bad ? TRY_BAD_PASSWORD : TRY_FAILED;
}

int wifi_forget(int id)
{
	if (okf("REMOVE_NETWORK %d", id))
		return -1;
	return ok("SAVE_CONFIG");
}

int wifi_disconnect(void) { return ok("DISCONNECT"); }
int wifi_reconnect(void) { return ok("RECONNECT"); }

int wifi_power_save(void)
{
	char cmd[64], line[64] = "";
	FILE *f;

	if (sys_simulated())
		return 1;
	/* The name comes from our own socket directory; keep it shell-safe. */
	for (const char *c = wifi_ifname(); *c; c++)
		if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789-_.", *c))
			return -1;
	snprintf(cmd, sizeof(cmd), "iw dev %s get power_save 2>/dev/null",
		 wifi_ifname());
	f = popen(cmd, "r");
	if (!f)
		return -1;
	if (!fgets(line, sizeof(line), f))
		line[0] = 0;
	pclose(f);
	return strstr(line, ": on") ? 1 : strstr(line, ": off") ? 0 : -1;
}

int wifi_set_power_save(int on)
{
	return sys_run((const char *const[]){ "iw", "dev", wifi_ifname(), "set",
					      "power_save", on ? "on" : "off",
					      NULL });
}
