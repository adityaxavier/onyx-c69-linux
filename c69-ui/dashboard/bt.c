// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bluetooth through bluetoothd's D-Bus interface. Nothing here waits for an
 * answer: every call returns at once and its result arrives in bt_process().
 */
#define _GNU_SOURCE
#include <dbus/dbus.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bt.h"
#include "sys.h"

#define BLUEZ "org.bluez"
#define ADAPTER BLUEZ ".Adapter1"
#define DEVICE BLUEZ ".Device1"
#define BATTERY BLUEZ ".Battery1"
#define PROPS DBUS_INTERFACE_PROPERTIES
#define OBJECTS "org.freedesktop.DBus.ObjectManager"
#define AGENT_PATH "/c69/agent"
#define MAX_DEVICES 48
#define VISIBLE_SECONDS 180

static DBusConnection *bus;
static struct bt_status status;
static struct bt_question question;
static struct bt_device devices[MAX_DEVICES];
static int ndevices, dirty, loading, changed, on_bus, accept_requests, agent_ready;
static char adapter[128];
static char message[160];
static DBusMessage *asked; /* the agent call that waits for an answer */

enum op { OP_NONE, OP_HELLO, OP_LOAD, OP_AGENT, OP_POWER, OP_SEARCH, OP_VISIBLE,
	  OP_TRUST, OP_PAIR, OP_CONNECT, OP_DISCONNECT, OP_FORGET };
struct call { enum op op; char path[128]; };

static void say(const char *fmt, const char *what)
{
	snprintf(message, sizeof(message), fmt, what);
	changed = 1;
}

static const char *name_of(const char *path)
{
	for (int i = 0; i < ndevices; i++)
		if (!strcmp(devices[i].path, path))
			return devices[i].name;
	return "The device";
}

/* ---- sending ---- */

static void on_reply(DBusPendingCall *p, void *data);
static void joined_bus(DBusMessage *hello);

static void call(DBusMessage *m, enum op op, const char *path, int timeout_ms)
{
	DBusPendingCall *p = NULL;
	struct call *c = calloc(1, sizeof(*c));

	if (m && c && dbus_connection_send_with_reply(bus, m, &p, timeout_ms) &&
	    p) {
		c->op = op;
		snprintf(c->path, sizeof(c->path), "%s", path ? path : "");
		dbus_pending_call_set_notify(p, on_reply, c, free);
		dbus_pending_call_unref(p);
	} else {
		free(c);
	}
	if (m)
		dbus_message_unref(m);
}

static DBusMessage *method(const char *path, const char *interface,
			   const char *name)
{
	return dbus_message_new_method_call(BLUEZ, path, interface, name);
}

static void set_bool(const char *path, const char *interface, const char *prop,
		     int on, enum op op)
{
	DBusMessage *m = method(path, PROPS, "Set");
	DBusMessageIter it, v;
	dbus_bool_t b = on;

	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &interface);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
	dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &v);
	dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &b);
	dbus_message_iter_close_container(&it, &v);
	call(m, op, path, 10000);
}

static void load(void)
{
	if (loading) {
		dirty = 1;
		return;
	}
	loading = 1;
	dirty = 0;
	call(method("/", OBJECTS, "GetManagedObjects"), OP_LOAD, NULL, 5000);
}

static void register_agent(void)
{
	DBusMessage *m = method("/org/bluez", BLUEZ ".AgentManager1",
				"RegisterAgent");
	const char *path = AGENT_PATH, *can = "DisplayYesNo";

	dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path,
				 DBUS_TYPE_STRING, &can, DBUS_TYPE_INVALID);
	call(m, OP_AGENT, NULL, 5000);
}

/* ---- reading ---- */

static void copy_string(DBusMessageIter *v, char *out, size_t n)
{
	int t = dbus_message_iter_get_arg_type(v);
	const char *s;

	if (t != DBUS_TYPE_STRING && t != DBUS_TYPE_OBJECT_PATH)
		return;
	dbus_message_iter_get_basic(v, &s);
	if ((size_t)snprintf(out, n, "%s", s) < n)
		return;
	/* Cut short: not in the middle of a character. */
	for (n--; n && ((unsigned char)s[n] & 0xc0) == 0x80; n--)
		;
	out[n] = 0;
}

static void copy_bool(DBusMessageIter *v, int *out)
{
	dbus_bool_t b;

	if (dbus_message_iter_get_arg_type(v) != DBUS_TYPE_BOOLEAN)
		return;
	dbus_message_iter_get_basic(v, &b);
	*out = b;
}

static void read_property(const char *interface, const char *key,
			  DBusMessageIter *v, struct bt_status *s,
			  struct bt_device *d)
{
	if (!strcmp(interface, ADAPTER)) {
		if (!strcmp(key, "Alias"))
			copy_string(v, s->name, sizeof(s->name));
		else if (!strcmp(key, "Address"))
			copy_string(v, s->address, sizeof(s->address));
		else if (!strcmp(key, "Powered"))
			copy_bool(v, &s->powered);
		else if (!strcmp(key, "Discovering"))
			copy_bool(v, &s->searching);
		else if (!strcmp(key, "Discoverable"))
			copy_bool(v, &s->visible);
	} else if (!strcmp(interface, DEVICE)) {
		if (!strcmp(key, "Alias"))
			copy_string(v, d->name, sizeof(d->name));
		else if (!strcmp(key, "Address"))
			copy_string(v, d->address, sizeof(d->address));
		else if (!strcmp(key, "Icon"))
			copy_string(v, d->icon, sizeof(d->icon));
		else if (!strcmp(key, "Paired"))
			copy_bool(v, &d->paired);
		else if (!strcmp(key, "Connected"))
			copy_bool(v, &d->connected);
		else if (!strcmp(key, "RSSI") &&
			 dbus_message_iter_get_arg_type(v) == DBUS_TYPE_INT16) {
			dbus_int16_t r;

			dbus_message_iter_get_basic(v, &r);
			d->rssi = r;
		}
	} else if (!strcmp(interface, BATTERY) && !strcmp(key, "Percentage") &&
		   dbus_message_iter_get_arg_type(v) == DBUS_TYPE_BYTE) {
		unsigned char c;

		dbus_message_iter_get_basic(v, &c);
		d->battery = c;
	}
}

static int by_use(const void *a, const void *b)
{
	const struct bt_device *x = a, *y = b;

	if (x->connected != y->connected)
		return y->connected - x->connected;
	if (x->paired != y->paired)
		return y->paired - x->paired;
	/* Not by signal: rows that keep trading places are hard to hit. */
	return strcmp(x->path, y->path);
}

/* The reply to GetManagedObjects: a{oa{sa{sv}}} */
static void read_objects(DBusMessage *m)
{
	struct bt_status s = { .service = 1, .busy = status.busy };
	static struct bt_device d[MAX_DEVICES];
	char found[128] = "";
	int n = 0;
	DBusMessageIter it, objs;

	if (strcmp(dbus_message_get_signature(m), "a{oa{sa{sv}}}"))
		return;
	dbus_message_iter_init(m, &it);
	dbus_message_iter_recurse(&it, &objs);
	for (; dbus_message_iter_get_arg_type(&objs) == DBUS_TYPE_DICT_ENTRY;
	     dbus_message_iter_next(&objs)) {
		struct bt_device dev = { .battery = -1 };
		int is_device = 0;
		const char *path;
		DBusMessageIter obj, ifs;

		dbus_message_iter_recurse(&objs, &obj);
		dbus_message_iter_get_basic(&obj, &path);
		dbus_message_iter_next(&obj);
		dbus_message_iter_recurse(&obj, &ifs);
		for (; dbus_message_iter_get_arg_type(&ifs) ==
		       DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&ifs)) {
			DBusMessageIter pair, props;
			const char *interface;

			dbus_message_iter_recurse(&ifs, &pair);
			dbus_message_iter_get_basic(&pair, &interface);
			if (!strcmp(interface, ADAPTER)) {
				if (found[0])
					continue; /* the first one only */
				snprintf(found, sizeof(found), "%s", path);
			}
			is_device |= !strcmp(interface, DEVICE);
			dbus_message_iter_next(&pair);
			dbus_message_iter_recurse(&pair, &props);
			for (; dbus_message_iter_get_arg_type(&props) ==
			       DBUS_TYPE_DICT_ENTRY;
			     dbus_message_iter_next(&props)) {
				DBusMessageIter prop, v;
				const char *key;

				dbus_message_iter_recurse(&props, &prop);
				dbus_message_iter_get_basic(&prop, &key);
				dbus_message_iter_next(&prop);
				dbus_message_iter_recurse(&prop, &v);
				read_property(interface, key, &v, &s, &dev);
			}
		}
		if (is_device && n < MAX_DEVICES &&
		    strlen(path) < sizeof(dev.path)) {
			strcpy(dev.path, path);
			d[n++] = dev;
		}
	}
	qsort(d, n, sizeof(d[0]), by_use);
	s.available = found[0] != 0;
	if (strcmp(found, adapter) || memcmp(&s, &status, sizeof(s)) ||
	    n != ndevices || memcmp(d, devices, n * sizeof(d[0])))
		changed = 1;
	strcpy(adapter, found);
	status = s;
	memcpy(devices, d, n * sizeof(d[0]));
	ndevices = n;
}

/* ---- results ---- */

static void explain(enum op op, const char *path, DBusMessage *m)
{
	const char *e = dbus_message_get_error_name(m), *text = "";
	const char *name = name_of(path);

	dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &text,
			      DBUS_TYPE_INVALID);
	e = !strncmp(e, BLUEZ ".Error.", 16) ? e + 16 : e;
	if (op == OP_POWER)
		say("Bluetooth could not be switched%s", "");
	else if (op == OP_SEARCH)
		say("Could not search, try again shortly%s", "");
	else if (!strcmp(e, "AuthenticationCanceled"))
		say("Pairing was cancelled%s", "");
	else if (!strcmp(e, "AuthenticationFailed"))
		say("%s did not accept the code", name);
	else if (!strcmp(e, "AuthenticationRejected"))
		say("%s refused to pair", name);
	else if (strstr(text, "profile-unavailable") ||
		 !strcmp(e, "NotAvailable"))
		say("%s has nothing this reader can use", name);
	else if (op == OP_PAIR || op == OP_CONNECT)
		say("Could not reach %s. Is it on and nearby?", name);
	else if (op == OP_FORGET || op == OP_DISCONNECT || op == OP_VISIBLE)
		say("That did not work%s", "");
}

static void on_reply(DBusPendingCall *p, void *data)
{
	struct call c = *(struct call *)data;
	DBusMessage *m = dbus_pending_call_steal_reply(p);
	int failed = dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_ERROR;

	if (c.op == OP_PAIR || c.op == OP_CONNECT || c.op == OP_DISCONNECT) {
		status.busy = NULL;
		changed = 1;
	}
	if (c.op == OP_HELLO) {
		if (failed)
			dbus_connection_close(bus); /* bt_poll() tries again */
		else
			joined_bus(m);
		dbus_message_unref(m);
		return;
	}
	if (c.op == OP_LOAD) {
		loading = 0;
		if (!failed) {
			read_objects(m);
		} else if (status.service || ndevices) {
			memset(&status, 0, sizeof(status));
			ndevices = 0;
			adapter[0] = 0;
			changed = 1;
		}
		if (failed)
			agent_ready = 0; /* a new bluetoothd needs it again */
	} else if (c.op == OP_AGENT) {
		agent_ready = !failed;
	} else if (c.op == OP_PAIR && failed &&
		   dbus_message_is_error(m, BLUEZ ".Error.AlreadyExists")) {
		bt_connect(c.path);
	} else if (failed && c.op != OP_NONE) {
		explain(c.op, c.path, m);
	} else if (c.op == OP_PAIR) {
		/* Trusted devices may come back by themselves later. */
		set_bool(c.path, DEVICE, "Trusted", 1, OP_TRUST);
		bt_connect(c.path);
	} else if (c.op == OP_CONNECT) {
		say("Connected to %s", name_of(c.path));
	}
	dbus_message_unref(m);
	if (c.op != OP_LOAD && c.op != OP_AGENT)
		load();
}

/* ---- pairing questions from bluetoothd ---- */

static void answer(DBusMessage *to, const char *error)
{
	DBusMessage *r = error ? dbus_message_new_error(to, error, "")
			       : dbus_message_new_method_return(to);

	dbus_connection_send(bus, r, NULL);
	dbus_message_unref(r);
}

static void question_over(void)
{
	if (question.kind)
		changed = 1;
	question.kind = ASK_NOTHING;
	if (asked)
		dbus_message_unref(asked);
	asked = NULL;
}

static void ask(int kind, const char *path, const char *code, DBusMessage *m)
{
	question_over();
	question.kind = kind;
	snprintf(question.code, sizeof(question.code), "%s", code);
	snprintf(question.device, sizeof(question.device), "%s", name_of(path));
	asked = m ? dbus_message_ref(m) : NULL;
	changed = 1;
}

static int is_keyboard(const char *path)
{
	for (int i = 0; i < ndevices; i++)
		if (!strcmp(devices[i].path, path))
			return strstr(devices[i].icon, "keyboard") != NULL;
	return 0;
}

static DBusHandlerResult agent_call(DBusConnection *c, DBusMessage *m,
				    void *data)
{
	const char *what = dbus_message_get_member(m), *path = "", *s;
	const char *from = dbus_message_get_sender(m);
	dbus_uint32_t n = 0;
	char code[24] = "";

	(void)c;
	(void)data;
	if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL ||
	    !dbus_message_has_interface(m, BLUEZ ".Agent1") || !what || !from)
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	if (!strcmp(what, "Cancel") || !strcmp(what, "Release")) {
		if (!strcmp(what, "Release"))
			agent_ready = 0;
		question_over();
		answer(m, NULL);
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	dbus_message_get_args(m, NULL, DBUS_TYPE_OBJECT_PATH, &path,
			      DBUS_TYPE_INVALID);
	/* Something we did not start, while nobody is looking. */
	if (!status.busy && !accept_requests) {
		answer(m, BLUEZ ".Error.Rejected");
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	if (!strcmp(what, "RequestConfirmation") &&
	    dbus_message_get_args(m, NULL, DBUS_TYPE_OBJECT_PATH, &path,
				  DBUS_TYPE_UINT32, &n, DBUS_TYPE_INVALID)) {
		snprintf(code, sizeof(code), "%06u", n);
		ask(ASK_SAME_CODE, path, code, m);
	} else if (!strcmp(what, "RequestAuthorization")) {
		if (status.busy)
			answer(m, NULL); /* the person just chose it */
		else
			ask(ASK_ALLOW, path, "", m);
	} else if (!strcmp(what, "AuthorizeService")) {
		answer(m, NULL);
	} else if (!strcmp(what, "DisplayPasskey") &&
		   dbus_message_get_args(m, NULL, DBUS_TYPE_OBJECT_PATH, &path,
					 DBUS_TYPE_UINT32, &n,
					 DBUS_TYPE_INVALID)) {
		snprintf(code, sizeof(code), "%06u", n);
		/* Repeated for every key typed: show it once. */
		if (question.kind != ASK_TYPE_CODE ||
		    strcmp(question.code, code))
			ask(ASK_TYPE_CODE, path, code, NULL);
		answer(m, NULL);
	} else if (!strcmp(what, "DisplayPinCode") &&
		   dbus_message_get_args(m, NULL, DBUS_TYPE_OBJECT_PATH, &path,
					 DBUS_TYPE_STRING, &s,
					 DBUS_TYPE_INVALID)) {
		ask(ASK_TYPE_CODE, path, s, NULL);
		answer(m, NULL);
	} else if (!strcmp(what, "RequestPinCode")) {
		/* Bluetooth 2.0 and older. Keyboards need a code to type,
		 * things without keys expect 0000. */
		DBusMessage *r = dbus_message_new_method_return(m);

		s = "0000";
		if (is_keyboard(path)) {
			if (getrandom(&n, sizeof(n), 0) != sizeof(n))
				n = (dbus_uint32_t)time(NULL);
			snprintf(code, sizeof(code), "%06u", n % 1000000);
			s = code;
			ask(ASK_TYPE_CODE, path, code, NULL);
		}
		dbus_message_append_args(r, DBUS_TYPE_STRING, &s,
					 DBUS_TYPE_INVALID);
		dbus_connection_send(bus, r, NULL);
		dbus_message_unref(r);
	} else {
		answer(m, BLUEZ ".Error.Rejected");
	}
	return DBUS_HANDLER_RESULT_HANDLED;
}

static DBusHandlerResult on_signal(DBusConnection *c, DBusMessage *m, void *d)
{
	const char *name, *old, *new;

	(void)c;
	(void)d;
	if (dbus_message_is_signal(m, DBUS_INTERFACE_DBUS, "NameOwnerChanged") &&
	    dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &name,
				  DBUS_TYPE_STRING, &old, DBUS_TYPE_STRING,
				  &new, DBUS_TYPE_INVALID) &&
	    !strcmp(name, BLUEZ)) {
		agent_ready = 0;
		question_over();
		status.busy = NULL;
	}
	if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_SIGNAL)
		dirty = 1;
	return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* ---- a chip without an address ---- */

/*
 * These chips can leave the factory without a Bluetooth address of their own,
 * and the kernel then keeps the adapter back until it is given one. Make one
 * up, once, and keep it, because paired devices know the reader by it.
 */
#define BTPROTO_HCI 1
#define HCI_CHANNEL_CONTROL 3
#define MGMT_READ_UNCONF 0x0036
#define MGMT_READ_CONFIG 0x0037
#define MGMT_SET_PUBLIC 0x0039
#define NEEDS_PUBLIC_ADDRESS 2

struct mgmt { uint16_t op, index, len; unsigned char data[506]; };

static int mgmt(int fd, struct mgmt *m, int op, int index, const void *data,
		int len)
{
	struct mgmt q = { op, index, len, { 0 } };

	if (len)
		memcpy(q.data, data, len);
	if (write(fd, &q, 6 + len) != 6 + len)
		return -1;
	for (int i = 0; i < 20; i++) {
		struct pollfd p = { .fd = fd, .events = POLLIN };

		if (poll(&p, 1, 200) <= 0 || read(fd, m, sizeof(*m)) < 9)
			return -1;
		/* Command complete or status, for this command. */
		if ((m->op == 1 || m->op == 2) &&
		    (m->data[0] | m->data[1] << 8) == op)
			return m->op == 1 && !m->data[2] ? 0 : -1;
	}
	return -1;
}

static int own_address(unsigned char *a)
{
	unsigned b[6];
	char s[32];
	FILE *f;

	if (!sys_read("/etc/c69/bt-address", s, sizeof(s)) &&
	    sscanf(s, "%x:%x:%x:%x:%x:%x", b + 5, b + 4, b + 3, b + 2, b + 1,
		   b) == 6) {
		for (int i = 0; i < 6; i++)
			a[i] = b[i];
		return 0;
	}
	if (getrandom(a, 6, 0) != 6)
		return -1;
	a[5] = (a[5] & 0xfc) | 2; /* marked as not from a manufacturer */
	a[2] = 0x69;              /* clear of the reserved range */
	mkdir(sys_path("/etc/c69"), 0755);
	f = fopen(sys_path("/etc/c69/bt-address"), "w");
	if (!f)
		return -1;
	fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x\n", a[5], a[4], a[3], a[2],
		a[1], a[0]);
	return fclose(f);
}

static void give_address(void)
{
	struct { uint16_t family, dev, channel; } sa = { AF_BLUETOOTH, 0xffff,
							 HCI_CHANNEL_CONTROL };
	unsigned char a[6];
	struct mgmt m;
	int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	int index;

	if (fd < 0)
		return;
	if (!bind(fd, (struct sockaddr *)&sa, sizeof(sa)) &&
	    !mgmt(fd, &m, MGMT_READ_UNCONF, 0xffff, NULL, 0) && m.data[3]) {
		index = m.data[5] | m.data[6] << 8;
		if (!mgmt(fd, &m, MGMT_READ_CONFIG, index, NULL, 0) &&
		    m.data[9] & NEEDS_PUBLIC_ADDRESS && !own_address(a))
			mgmt(fd, &m, MGMT_SET_PUBLIC, index, a, 6);
	}
	close(fd);
}

/* ---- called from outside ---- */

/* The steps of dbus_bus_get(), which would stop the screen until the bus
 * answers. */
static void connect_bus(void)
{
	static const DBusObjectPathVTable agent = { .message_function =
							    agent_call };
	const char *addr = getenv("DBUS_SYSTEM_BUS_ADDRESS");

	if (!addr && access("/run/dbus/system_bus_socket", F_OK))
		return;
	bus = dbus_connection_open_private(
		addr ? addr : "unix:path=/run/dbus/system_bus_socket", NULL);
	if (!bus)
		return;
	on_bus = 0;
	dbus_connection_set_exit_on_disconnect(bus, FALSE);
	dbus_connection_add_filter(bus, on_signal, NULL, NULL);
	dbus_connection_register_object_path(bus, AGENT_PATH, &agent, NULL);
	call(dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
					  DBUS_INTERFACE_DBUS, "Hello"),
	     OP_HELLO, NULL, 20000);
}

static void joined_bus(DBusMessage *hello)
{
	const char *name;

	if (!dbus_message_get_args(hello, NULL, DBUS_TYPE_STRING, &name,
				   DBUS_TYPE_INVALID))
		return;
	dbus_bus_set_unique_name(bus, name);
	dbus_bus_add_match(bus, "type='signal',sender='" BLUEZ "'", NULL);
	dbus_bus_add_match(bus, "type='signal',sender='" DBUS_SERVICE_DBUS
			   "',member='NameOwnerChanged',arg0='" BLUEZ "'",
			   NULL);
	on_bus = 1;
	load();
}

void bt_init(void)
{
	bt_poll();
}

void bt_poll(void)
{
	static int wait;

	if (!bus)
		connect_bus();
	if (!bus)
		return;
	if (!on_bus) {
		bt_process();
		return;
	}
	if (dirty || !status.service)
		load();
	if (status.service && !agent_ready)
		register_agent();
	if (status.service && !status.available && wait-- <= 0) {
		if (!sys_simulated())
			give_address();
		wait = 5;
	}
	bt_process();
}

int bt_pollfd(struct pollfd *p)
{
	int fd;

	if (!bus || !dbus_connection_get_unix_fd(bus, &fd))
		return 0;
	*p = (struct pollfd){ .fd = fd, .events = POLLIN };
	if (dbus_connection_has_messages_to_send(bus))
		p->events |= POLLOUT;
	return 1;
}

void bt_process(void)
{
	if (!bus)
		return;
	dbus_connection_read_write(bus, 0);
	while (dbus_connection_dispatch(bus) == DBUS_DISPATCH_DATA_REMAINS)
		;
	if (dbus_connection_get_is_connected(bus))
		return;
	question_over();
	dbus_connection_close(bus);
	dbus_connection_unref(bus);
	bus = NULL;
	memset(&status, 0, sizeof(status));
	ndevices = loading = agent_ready = on_bus = 0;
	adapter[0] = 0;
	changed = 1;
}

const struct bt_status *bt_status(void) { return &status; }
const struct bt_question *bt_question(void) { return &question; }

int bt_devices(struct bt_device *d, int max)
{
	int n = ndevices < max ? ndevices : max;

	memcpy(d, devices, n * sizeof(*d));
	return n;
}

const char *bt_message(void)
{
	static char s[sizeof(message)];

	if (!message[0])
		return NULL;
	strcpy(s, message);
	message[0] = 0;
	return s;
}

int bt_changed(void)
{
	int c = changed;

	changed = 0;
	return c;
}

void bt_set_power(int on)
{
	if (bus && adapter[0])
		set_bool(adapter, ADAPTER, "Powered", on, OP_POWER);
}

void bt_search(int on)
{
	if (bus && adapter[0] && status.powered)
		call(method(adapter, ADAPTER,
			    on ? "StartDiscovery" : "StopDiscovery"),
		     on ? OP_SEARCH : OP_NONE, NULL, 10000);
}

void bt_set_visible(int on)
{
	DBusMessage *m;
	DBusMessageIter it, v;
	const char *interface = ADAPTER, *prop = "DiscoverableTimeout";
	dbus_uint32_t s = VISIBLE_SECONDS;

	if (!bus || !adapter[0])
		return;
	m = method(adapter, PROPS, "Set");
	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &interface);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
	dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "u", &v);
	dbus_message_iter_append_basic(&v, DBUS_TYPE_UINT32, &s);
	dbus_message_iter_close_container(&it, &v);
	call(m, OP_NONE, NULL, 5000);
	set_bool(adapter, ADAPTER, "Discoverable", on, OP_VISIBLE);
}

static void device_call(const char *path, const char *name, enum op op,
			const char *busy, int timeout_ms)
{
	if (!bus || status.busy)
		return;
	status.busy = busy;
	changed = 1;
	call(method(path, DEVICE, name), op, path, timeout_ms);
}

void bt_pair(const char *path)
{
	device_call(path, "Pair", OP_PAIR, "Pairing...", 90000);
}

void bt_connect(const char *path)
{
	device_call(path, "Connect", OP_CONNECT, "Connecting...", 45000);
}

void bt_disconnect(const char *path)
{
	device_call(path, "Disconnect", OP_DISCONNECT, "Disconnecting...",
		    15000);
}

/* Stops bt_pair() or bt_connect(), which then report how they ended. */
void bt_cancel(const char *path)
{
	if (!bus)
		return;
	call(method(path, DEVICE, "CancelPairing"), OP_NONE, NULL, 5000);
	call(method(path, DEVICE, "Disconnect"), OP_NONE, NULL, 15000);
}

void bt_forget(const char *path)
{
	DBusMessage *m;

	if (!bus || !adapter[0])
		return;
	m = method(adapter, ADAPTER, "RemoveDevice");
	dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path,
				 DBUS_TYPE_INVALID);
	call(m, OP_FORGET, path, 10000);
}

void bt_answer(int yes)
{
	if (asked)
		answer(asked, yes ? NULL : BLUEZ ".Error.Rejected");
	question_over();
}

void bt_accept_requests(int on) { accept_requests = on; }
