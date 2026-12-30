/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef WIFI_H
#define WIFI_H

enum wifi_sec { SEC_OPEN, SEC_PSK, SEC_SAE, SEC_UNSUPPORTED };

struct wifi_net {
	unsigned char ssid[32];
	int ssid_len;
	char name[100];   /* printable */
	int dbm;
	enum wifi_sec sec;
	int saved_id;     /* -1 if not saved */
};

struct wifi_status {
	int available;    /* wpa_supplicant answers */
	int connected;
	int connecting;
	int current_id;
	char name[100];
	char ip[40];
	int freq, dbm;
};

void wifi_status(struct wifi_status *s);
int wifi_scan(void);
/* Networks in range, strongest first, one entry per name. */
int wifi_networks(struct wifi_net *n, int max);

/* Starts connecting. pass is NULL for open or saved networks. */
int wifi_connect(const struct wifi_net *n, const char *pass);
enum wifi_try { TRY_IDLE, TRY_BUSY, TRY_OK, TRY_BAD_PASSWORD, TRY_FAILED };
/* Call about once a second after wifi_connect() until it is not BUSY. */
enum wifi_try wifi_connect_poll(void);

/* Set when it connected but wpa_supplicant may not write its config file. */
extern int wifi_not_saved;

int wifi_forget(int saved_id);
int wifi_disconnect(void);
int wifi_reconnect(void);
const char *wifi_ifname(void);
int wifi_power_save(void); /* 1, 0, or -1 unknown */
int wifi_set_power_save(int on);
#endif
