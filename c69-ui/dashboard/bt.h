/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BT_H
#define BT_H
#include <poll.h>

struct bt_status {
	int service;      /* bluetoothd is running */
	int available;    /* it has a working adapter */
	int powered, searching, visible;
	char name[64], address[18];
	const char *busy; /* "Pairing..." and so on, or NULL */
};

struct bt_device {
	char path[128];   /* names the device in the calls below */
	char name[64], address[18], icon[32];
	int paired, connected;
	int rssi;         /* 0 = not in range just now */
	int battery;      /* percent, -1 = unknown */
};

/* A question from pairing that a person has to see. */
struct bt_question {
	enum { ASK_NOTHING, ASK_SAME_CODE, ASK_ALLOW, ASK_TYPE_CODE } kind;
	char code[24];
	char device[64];
};

void bt_init(void);
/* Call every couple of seconds: finds the service and keeps lists fresh. */
void bt_poll(void);
int bt_pollfd(struct pollfd *p);
void bt_process(void);

const struct bt_status *bt_status(void);
int bt_devices(struct bt_device *d, int max);
const struct bt_question *bt_question(void);
/* What to tell the person, once, or NULL. */
const char *bt_message(void);
/* 1 once after anything above has changed. */
int bt_changed(void);

void bt_set_power(int on);
void bt_search(int on);
void bt_set_visible(int on);
void bt_pair(const char *path); /* and connect */
void bt_connect(const char *path);
void bt_disconnect(const char *path);
void bt_cancel(const char *path);
void bt_forget(const char *path);
void bt_answer(int yes);
/* Strangers' pairing requests are refused unless this is on. */
void bt_accept_requests(int on);
#endif
