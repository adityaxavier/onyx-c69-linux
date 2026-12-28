/* SPDX-License-Identifier: GPL-2.0-only */
/* Starts Chromium and talks the DevTools protocol to it over a pipe. */
#ifndef CDP_H
#define CDP_H
#include "cJSON.h"

/* Exactly one of result and error is set. Both belong to the caller. */
typedef void (*cdp_cb)(const cJSON *result, const char *error, int arg);
typedef void (*cdp_event)(const char *method, const cJSON *params,
			  const char *session);

/* user: the account Chromium runs as when we are root. dir: its home. */
int cdp_start(const char *engine, const char *user, const char *dir,
	      cdp_event on_event);
int cdp_fd(void);
/* Handles everything that has arrived. -1 once Chromium is gone. */
int cdp_read(void);
/* session may be NULL for the browser itself. Takes over params. */
void cdp_call(const char *session, const char *method, cJSON *params,
	      cdp_cb cb, int arg);
/* Lets Chromium write its cookies to disk, then makes sure it is gone. */
void cdp_stop(void);

/* params from a printf format; use %s only for text that needs no escaping. */
cJSON *cdp_params(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *js_str(const cJSON *o, const char *key); /* "" if missing */
double js_num(const cJSON *o, const char *key);
#endif
