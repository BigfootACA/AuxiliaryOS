// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "sensor-ipcbus-test"
#include <kernel/tests/selftest.h>
#include <kernel/tests/ipcbus-wait.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ipc/uevent.h>
#include <kernel/core/driver.h>
#include <kernel/sensors/sensor.h>
#include <kernel/task/task.h>
#include <errno.h>
#include <libfdt.h>
#include <string.h>
#include <stdio.h>
#include "../fixtures/sensor-sim.h"
#include "../../ipc/ipcbus/ipcbus-private.h"

#define SENSOR_TEST_PATH_MAX 192

static unsigned passed, failed;

static bool check(bool ok, const char *what)
{
	if (ok)
		passed++;
	else
		failed++, log_error("FAIL: %s", what);
	return ok;
}

static bool property(const char *path, const char *name, void *buffer,
		     size_t size, size_t *length)
{
	return !ipcbus_kproperty_get(path, name, buffer, size, length, NULL);
}

static bool denied_property(const char *path, const char *name)
{
	perm_cred cred = { .uid = 1234, .gid = 1234 };
	ipcbus_property *prop = NULL;
	int r = ipcbus_property_lookup(path, name, &cred, PERM_READ, &prop,
				       NULL);
	if (prop)
		ipcbus_property_put(prop);
	return r == EACCES;
}

static bool denied_property_write(const char *path, const char *name)
{
	perm_cred cred = { .uid = 1234, .gid = 1234 };
	ipcbus_property *prop = NULL;
	int r = ipcbus_property_lookup(path, name, &cred, PERM_WRITE, &prop,
				       NULL);
	if (prop)
		ipcbus_property_put(prop);
	return r == EACCES;
}

static int write_output_test(const char *path, const char *key, bool wrong_type,
			     bool valid_first, int32_t *status)
{
	uint64_t buffer[32];
	ipcbus_writer writer;
	const void *data;
	size_t length;
	int r;
	ipcbus_writer_init(&writer, buffer, sizeof(buffer));
	ipcbus_write_map_begin(&writer);
	if (valid_first) {
		ipcbus_write_key(&writer, "0");
		ipcbus_write_int(&writer, 5678);
	}
	ipcbus_write_key(&writer, key);
	if (wrong_type)
		ipcbus_write_string(&writer, "invalid");
	else
		ipcbus_write_int(&writer, 5678);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &data, &length);
	if (!r)
		r = ipcbus_kproperty_write(path, "Outputs", data, length, 0,
					   status);
	ipcbus_writer_fini(&writer);
	return r;
}

static bool denied_method(const char *path, const char *name)
{
	perm_cred cred = { .uid = 1234, .gid = 1234 };
	ipcbus_method *method = NULL;
	int r = ipcbus_call_lookup(path, name, &cred, &method);
	if (method)
		ipcbus_method_put(method);
	return r == EACCES;
}

static bool denied_channel(const char *path, const char *name)
{
	perm_cred cred = { .uid = 1234, .gid = 1234 };
	ipcbus_entry *entry = NULL;
	bool denied = false;
	if (ipcbus_entry_get(IPCBUS_KIND_CHANNEL, path, name, false, &entry))
		return false;
	spinlock_lock(&entry->lock);
	if (entry->ch)
		denied = !ipcbus_perm_allows_locked(
			ipcbus_entry_perm_locked(entry), &cred, PERM_READ);
	spinlock_unlock(&entry->lock);
	ipcbus_entry_put(entry);
	return denied;
}

static bool denied_getter(const char *path, const char *name)
{
	ipcbus_kread read = { .uid = 1234, .gid = 1234, .pid = 42, .tgid = 42 };
	ipcbus_property *prop = NULL;
	ipcbus_pvalue *value = NULL;
	int r = ipcbus_property_lookup(path, name, NULL, 0, &prop, NULL);
	if (!r)
		r = ipcbus_property_refresh(prop, &value, &read);
	if (value)
		ipcbus_pvalue_put(value);
	if (prop)
		ipcbus_property_put(prop);
	return r == EACCES;
}

static bool uevent_sequence_as(uid_t uid, int64_t *sequence)
{
	perm_cred cred = { .uid = uid, .gid = uid };
	ipcbus_kread read = { .uid = uid, .gid = uid, .pid = 42, .tgid = 42 };
	ipcbus_property *prop = NULL;
	ipcbus_pvalue *value = NULL;
	int r = ipcbus_property_lookup("/kernel/uevent", "Sequence", &cred,
				       PERM_READ, &prop, NULL);
	if (!r)
		r = ipcbus_property_refresh(prop, &value, &read);
	bool ok =
		!r && value &&
		ipcbus_view_int(ipcbus_view_root(value->data, value->len, NULL),
				sequence);
	if (value)
		ipcbus_pvalue_put(value);
	if (prop)
		ipcbus_property_put(prop);
	return ok;
}

static bool replay_denied(uid_t uid)
{
	perm_cred cred = { .uid = uid, .gid = uid };
	ipcbus_method *method = NULL;
	int r = ipcbus_call_lookup("/kernel/uevent", "Replay", &cred,
				   &method);
	if (method)
		ipcbus_method_put(method);
	return r == EACCES;
}

static bool denied_handler(const char *path, const char *name)
{
	perm_cred cred = { .uid = 1234, .gid = 1234 };
	ipcbus_kread read = { .uid = 1234, .gid = 1234, .pid = 42, .tgid = 42 };
	ipcbus_method *method = NULL;
	ipcbus_kcall call = {
		.cred = &cred,
		.read = &read,
		.who = { .uid = 1234, .gid = 1234, .pid = 42, .tgid = 42 }
	};
	int32_t status = 0;
	int r = ipcbus_call_lookup(path, name, NULL, &method);
	if (!r)
		r = ipcbus_kmethod_invoke(method, &call, &status);
	if (method)
		ipcbus_method_put(method);
	return !r && status == -EACCES;
}

static int replay_contains(uint64_t after, uid_t uid, const char *id)
{
	static uint64_t result[8192];
	// Replay is admin only; a non-root admin still reads the public journal
	perm_cred cred = { .uid = uid, .gid = uid, .role = AUX_ROLE_ADMIN };
	ipcbus_kread caller = { .uid = uid, .gid = uid, .pid = 42, .tgid = 42 };
	ipcbus_method *method = NULL;
	ipcbus_writer writer;
	const void *data;
	size_t length;
	ipcbus_kcall call;
	int32_t status = 0;
	int found = -1;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "after");
	ipcbus_write_int(&writer, after);
	ipcbus_write_map_end(&writer);
	int r = ipcbus_writer_finish(&writer, &data, &length);
	if (!r)
		r = ipcbus_call_lookup("/kernel/uevent", "Replay", &cred,
				       &method);
	if (!r) {
		call = (ipcbus_kcall){ .req = data,
				       .req_len = length,
				       .kreply = result,
				       .cap = sizeof(result),
				       .cred = &cred,
				       .read = &caller };
		r = ipcbus_kmethod_invoke(method, &call, &status);
		if (!r && !status) {
			ipcbus_view page =
				ipcbus_view_root(result, call.reply_len, NULL);
			ipcbus_view events = ipcbus_view_get(page, "events");
			if (ipcbus_view_type(events) != IPCBUS_TYPE_ARRAY)
				goto out;
			found = 0;
			for (size_t i = 0; i < ipcbus_view_count(events); i++) {
				const char *name = ipcbus_view_string(
					ipcbus_view_get(ipcbus_view_at(events,
								       i),
							"DEVICE"),
					NULL);
				if (name && !strcmp(name, id))
					found = 1;
			}
		}
	}
out:
	if (method)
		ipcbus_method_put(method);
	ipcbus_writer_fini(&writer);
	return found;
}

static int receive_event(ipcbus_kconn *conn, const char *id, const char *action)
{
	struct ipcbus_recv_ent ent;
	size_t got;
	for (unsigned i = 0; i < 32; i++) {
		int r = ipcbus_kconn_recv(conn, NULL, 0, &ent, 1, 0, &got);
		if (r == EAGAIN)
			return 0;
		if (r)
			return -1;
		if (!got)
			return 0;
		ipcbus_view root = ipcbus_kconn_value(conn, &ent);
		const char *name = ipcbus_view_string(
			ipcbus_view_get(root, "DEVICE"), NULL);
		const char *kind = ipcbus_view_string(
			ipcbus_view_get(root, "ACTION"), NULL);
		bool found = ent.type == IPCBUS_MSG_EVENT && name && kind &&
			     !strcmp(name, id) && !strcmp(kind, action);
		if (ent.off != IPCBUS_OFF_NONE &&
		    ipcbus_kconn_recv(conn, &ent.handle, 1, NULL, 0, 0, &got))
			return -1;
		if (found)
			return 1;
	}
	return -1;
}

static bool receive_event_sequence(ipcbus_kconn *conn, const char *id,
				   uint64_t *seq)
{
	struct ipcbus_recv_ent ent;
	size_t got;
	for (unsigned i = 0; i < 32; i++) {
		int r = ipcbus_kconn_recv(conn, NULL, 0, &ent, 1, 0, &got);
		if (r || !got)
			return false;
		ipcbus_view root = ipcbus_kconn_value(conn, &ent);
		const char *name = ipcbus_view_string(
			ipcbus_view_get(root, "DEVICE"), NULL);
		const struct ipcbus_msg_hdr *msg =
			ipcbus_kconn_msg(conn, ent.off);
		bool found = ent.type == IPCBUS_MSG_EVENT && name && msg &&
			     !strcmp(name, id);
		if (found)
			*seq = msg->seq;
		if (ent.off != IPCBUS_OFF_NONE &&
		    ipcbus_kconn_recv(conn, &ent.handle, 1, NULL, 0, 0, &got))
			return false;
		if (found)
			return true;
	}
	return false;
}

static int bus_list_contains(const char *method_name, const char *path,
			     uid_t uid)
{
	static uint64_t result[16384];
	perm_cred cred = { .uid = uid, .gid = uid };
	ipcbus_kread caller = { .uid = uid, .gid = uid, .pid = 42, .tgid = 42 };
	ipcbus_method *method = NULL;
	ipcbus_writer writer;
	const void *data;
	size_t length;
	ipcbus_kcall call;
	int32_t status = 0;
	int found = -1;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "prefix");
	ipcbus_write_string(&writer, "/kernel/sensor");
	ipcbus_write_map_end(&writer);
	int r = ipcbus_writer_finish(&writer, &data, &length);
	if (!r)
		r = ipcbus_call_lookup("/bus", method_name, &cred, &method);
	if (!r) {
		call = (ipcbus_kcall){ .req = data,
				       .req_len = length,
				       .kreply = result,
				       .cap = sizeof(result),
				       .cred = &cred,
				       .read = &caller };
		r = ipcbus_kmethod_invoke(method, &call, &status);
		if (!r && status >= 0) {
			ipcbus_view rows =
				ipcbus_view_root(result, call.reply_len, NULL);
			if (!strcmp(method_name, "ListPage"))
				rows = ipcbus_view_get(rows, "entries");
			if (ipcbus_view_type(rows) != IPCBUS_TYPE_ARRAY)
				goto out;
			found = 0;
			for (size_t i = 0; i < ipcbus_view_count(rows); i++) {
				const char *name = ipcbus_view_string(
					ipcbus_view_get(ipcbus_view_at(rows, i),
							"path"),
					NULL);
				if (name && !strcmp(name, path))
					found = 1;
			}
		}
	}
out:
	if (method)
		ipcbus_method_put(method);
	ipcbus_writer_fini(&writer);
	return found;
}

static int receive_sensor_name(ipcbus_kconn *conn, const char *path)
{
	struct ipcbus_recv_ent ent;
	size_t got;
	for (unsigned i = 0; i < 32; i++) {
		int r = ipcbus_kconn_recv(conn, NULL, 0, &ent, 1, 0, &got);
		if (r == EAGAIN)
			return 0;
		if (r)
			return -1;
		if (!got)
			return 0;
		const struct ipcbus_msg_hdr *msg =
			ipcbus_kconn_msg(conn, ent.off);
		const char *name = NULL,
			   *entry = msg ? ipcbus_kconn_msg_name(msg, &name) :
					  NULL;
		bool found = entry && !strcmp(entry, path);
		if (ent.off != IPCBUS_OFF_NONE &&
		    ipcbus_kconn_recv(conn, &ent.handle, 1, NULL, 0, 0, &got))
			return -1;
		if (found)
			return 1;
	}
	return -1;
}

static int receive_monitor(ipcbus_kconn *conn)
{
	struct ipcbus_recv_ent ent;
	size_t got;
	int r = ipcbus_kconn_recv(conn, NULL, 0, &ent, 1, 0, &got);
	if (r == EAGAIN)
		return 0;
	if (r || !got)
		return -1;
	if (ent.off != IPCBUS_OFF_NONE &&
	    ipcbus_kconn_recv(conn, &ent.handle, 1, NULL, 0, 0, &got))
		return -1;
	return 1;
}

static int watched_method(ipcbus_kcall *call, void *priv)
{
	(void)call;
	(void)priv;
	return 0;
}

static int save_policy(const char *path, bool *present, uint32_t *uid,
		       int64_t *gid)
{
	ipcbus_writer writer;
	const void *data;
	size_t length;
	int r;
	*present = false;
	ipcbus_writer_init(&writer, NULL, 0);
	r = ipcbus_policy_write(&writer);
	if (r < 0)
		goto out;
	r = ipcbus_writer_finish(&writer, &data, &length);
	if (r)
		goto out;
	ipcbus_view policies = ipcbus_view_root(data, length, NULL);
	if (ipcbus_view_type(policies) != IPCBUS_TYPE_ARRAY) {
		r = EINVAL;
		goto out;
	}
	for (size_t i = 0; i < ipcbus_view_count(policies); i++) {
		ipcbus_view policy = ipcbus_view_at(policies, i);
		const char *prefix = ipcbus_view_string(
			ipcbus_view_get(policy, "prefix"), NULL);
		int64_t owner;
		if (!prefix || strcmp(prefix, path))
			continue;
		if (!ipcbus_view_int(ipcbus_view_get(policy, "uid"), &owner) ||
		    owner < 0 || owner > UINT32_MAX) {
			r = EINVAL;
			goto out;
		}
		*uid = (uint32_t)owner;
		*gid = -1;
		(void)ipcbus_view_int(ipcbus_view_get(policy, "gid"), gid);
		*present = true;
		break;
	}
	r = 0;
out:
	ipcbus_writer_fini(&writer);
	return r < 0 ? -r : r;
}

static int sensor_ipcbus_test(void)
{
	static struct sensor_sim sim;
	static struct sensor_sim named_first, named_second, named_device;
	static struct sensor_sim_dt named_dt;
	static const struct sensor_channel_spec channels[] = {
		{ .type = SENSOR_TYPE_VOLTAGE,
		  .modifier = SENSOR_MODIFIER_AXIS_X,
		  .flags = SENSOR_CH_RAW | SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 },
		  .label = "bus",
		  .min = -100,
		  .max = 100,
		  .resolution = 2,
		  .storage_bits = 16,
		  .real_bits = 12,
		  .shift = 1,
		  .big_endian = true,
		  .is_signed = true },
		{ .type = SENSOR_TYPE_CURRENT,
		  .flags = SENSOR_CH_RAW | SENSOR_CH_PROCESSED,
		  .scale = { 2, 1 },
		  .label = "load" },
	};
	static uint64_t buffer[4096], request[16], reply[64];
	size_t length, reply_length;
	const char *path = NULL;
	char sensor_path[SENSOR_TEST_PATH_MAX];
	char named_path[SENSOR_TEST_PATH_MAX] = { 0 };
	const void *data;
	bool oneshot;
	int64_t value, generation;
	int64_t public_sequence_before;
	uint64_t event_sequence;
	ipcbus_view root, channels_view;
	ipcbus_writer writer;
	ipcbus_kconn *events[4] = { 0 };
	struct ipcbus_sub *subscriptions[4] = { 0 };
	ipcbus_kconn *names[2] = { 0 };
	struct ipcbus_sub *name_subscriptions[2] = { 0 };
	ipcbus_kconn *monitors[2] = { 0 };
	struct ipcbus_sub *monitor_subscriptions[2] = { 0 };
	ipcbus_kconn *bus_monitors[2] = { 0 };
	struct ipcbus_sub *bus_monitor_subscriptions[2] = { 0 };
	ipcbus_kconn *method_watchers[2] = { 0 };
	struct ipcbus_sub *method_subscriptions[2] = { 0 };
	ipcbus_kmethod *watched = NULL;
	bool monitor_policy = false, bus_monitor_policy = false;
	bool old_bus_policy = false;
	uint32_t old_bus_uid = 0;
	int64_t old_bus_gid = -1;
	int r, status;

	passed = failed = 0;
	event_sequence = kernel_uevent_sequence();
	if (!check(uevent_sequence_as(1234, &public_sequence_before),
		   "read the unprivileged uevent cursor"))
		goto out;
	for (unsigned i = 0; i < ARRAYLEN(events); i++) {
		if (ipcbus_kconn_create(0, &events[i]) ||
		    ipcbus_kconn_subscribe_ex(events[i], "/kernel/uevent",
					      i < 2 ? "Events" : NULL,
					      i < 2  ? 0 :
					      i == 2 ? IPCBUS_REG_PREFIX :
						       IPCBUS_REG_MONITOR,
					      i, &subscriptions[i])) {
			check(false, "subscribe to sensor uevents");
			goto out;
		}
		if (i) {
			((ipcbus_sub *)subscriptions[i])->cred.uid = 1234;
			((ipcbus_sub *)subscriptions[i])->read_ctx =
				(ipcbus_kread){ .uid = 1234,
						.gid = 1234,
						.pid = 42,
						.tgid = 42 };
		}
	}
	for (unsigned i = 0; i < ARRAYLEN(names); i++) {
		if (ipcbus_kconn_create(0, &names[i]) ||
		    ipcbus_kconn_subscribe_ex(names[i], "/kernel/sensor", NULL,
					      IPCBUS_REG_NAMES, i,
					      &name_subscriptions[i])) {
			check(false, "subscribe to sensor name changes");
			goto out;
		}
		if (i) {
			((ipcbus_sub *)name_subscriptions[i])->cred.uid = 1234;
			((ipcbus_sub *)name_subscriptions[i])->read_ctx =
				(ipcbus_kread){ .uid = 1234,
						.gid = 1234,
						.pid = 42,
						.tgid = 42 };
		}
	}
	if (!check(!sensor_sim_init(&sim, channels, 2),
		   "create ipcbus sensor fixture"))
		goto out;
	sim.raw[0] = 321;
	sim.raw[1] = 42;
	if (!check(!sensor_sim_register(&sim),
		   "register ipcbus sensor fixture"))
		goto out;
	if (!check(property("/kernel/sensor", "Version", buffer, sizeof(buffer),
			    &length),
		   "read native sensor ABI version"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	check(ipcbus_view_int(root, &value) && value == 1,
	      "report native sensor ABI version 1");
	if (!check(property("/kernel/sensor", "Types", buffer, sizeof(buffer),
			    &length),
		   "read native sensor types"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	check(ipcbus_view_type(root) == IPCBUS_TYPE_ARRAY &&
		      ipcbus_view_count(root) >= 30,
	      "publish the complete native sensor type table");
	bool voltage_metadata = false, linear_accel_metadata = false;
	for (size_t index = 0; index < ipcbus_view_count(root); index++) {
		ipcbus_view entry = ipcbus_view_at(root, index);
		int64_t type;
		if (!ipcbus_view_int(ipcbus_view_get(entry, "type"), &type))
			continue;
		const char *unit = ipcbus_view_string(
			ipcbus_view_get(entry, "unit"), NULL);
		const char *iio =
			ipcbus_view_string(ipcbus_view_get(entry, "iio"), NULL);
		const char *class = ipcbus_view_string(
			ipcbus_view_get(entry, "class"), NULL);
		if (type == SENSOR_TYPE_VOLTAGE)
			voltage_metadata = unit && iio && class &&
					   !strcmp(unit, "V") &&
					   !strcmp(iio, "in_voltage") &&
					   !strcmp(class, "power");
		if (type == SENSOR_TYPE_LINEAR_ACCEL)
			linear_accel_metadata = iio && !*iio;
	}
	check(voltage_metadata, "expose type units and compatibility mappings");
	check(linear_accel_metadata, "linear acceleration has no IIO mapping");
	if (!check(property("/kernel/sensor", "Sensors", buffer, sizeof(buffer),
			    &length),
		   "list native sensors"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	for (size_t i = 0; i < ipcbus_view_count(root); i++) {
		const char *candidate =
			ipcbus_view_string(ipcbus_view_at(root, i), NULL);
		if (candidate && strstr(candidate, "/sensor-sim."))
			path = candidate;
	}
	if (!check(path != NULL, "list the simulated sensor object"))
		goto out;
	strlcpy(sensor_path, path, sizeof(sensor_path));
	path = sensor_path;
	bool identity_matrix =
		property(path, "MountMatrix", buffer, sizeof(buffer), &length);
	if (identity_matrix) {
		root = ipcbus_view_root(buffer, length, NULL);
		identity_matrix = ipcbus_view_type(root) == IPCBUS_TYPE_ARRAY &&
				  ipcbus_view_count(root) == 9;
		for (unsigned index = 0; identity_matrix && index < 9; index++)
			identity_matrix =
				ipcbus_view_int(ipcbus_view_at(root, index),
						&value) &&
				value == (index % 4 ? 0 : 1000000);
	}
	check(identity_matrix,
	      "default mount matrix is the identity in micro units");
	if (!check(!ipcbus_policy_set(path, 1234, -1),
		   "set sensor monitor test policy"))
		goto out;
	monitor_policy = true;
	for (unsigned i = 0; i < ARRAYLEN(monitors); i++) {
		if (ipcbus_kconn_create(0, &monitors[i]) ||
		    ipcbus_kconn_subscribe_ex(monitors[i], path, NULL,
					      IPCBUS_REG_MONITOR, i,
					      &monitor_subscriptions[i])) {
			check(false, "subscribe sensor method monitors");
			goto out;
		}
		if (i) {
			((ipcbus_sub *)monitor_subscriptions[i])->cred.uid =
				1234;
			((ipcbus_sub *)monitor_subscriptions[i])->read_ctx =
				(ipcbus_kread){ .uid = 1234,
						.gid = 1234,
						.pid = 42,
						.tgid = 42 };
		}
	}
	for (unsigned i = 0; i < ARRAYLEN(method_watchers); i++) {
		if (ipcbus_kconn_create(0, &method_watchers[i]) ||
		    ipcbus_kconn_subscribe_ex(method_watchers[i], path,
					      "WatchProbe", IPCBUS_REG_METHOD,
					      i, &method_subscriptions[i])) {
			check(false,
			      "subscribe sensor method existence watchers");
			goto out;
		}
		if (i) {
			((ipcbus_sub *)method_subscriptions[i])->cred.uid =
				1234;
			((ipcbus_sub *)method_subscriptions[i])->read_ctx =
				(ipcbus_kread){ .uid = 1234,
						.gid = 1234,
						.pid = 42,
						.tgid = 42 };
		}
	}
	if (!check(!ipcbus_kmethod_create_mode(path, "WatchProbe", 0, 0100,
					       watched_method, NULL, &watched),
		   "publish watched sensor method"))
		goto out;
	check(receive_monitor(method_watchers[0]) == 1 &&
		      receive_monitor(method_watchers[1]) == 0,
	      "sensor method existence is hidden from unprivileged watchers");
	ipcbus_kmethod_destroy(watched);
	watched = NULL;
	if (!check(!save_policy("/bus", &old_bus_policy, &old_bus_uid,
				&old_bus_gid),
		   "save bus monitor policy"))
		goto out;
	if (!check(!ipcbus_policy_set("/bus", 1234, -1),
		   "set bus monitor test policy"))
		goto out;
	bus_monitor_policy = true;
	for (unsigned i = 0; i < ARRAYLEN(bus_monitors); i++) {
		if (ipcbus_kconn_create(0, &bus_monitors[i]) ||
		    ipcbus_kconn_subscribe_ex(bus_monitors[i], "/bus", NULL,
					      IPCBUS_REG_MONITOR, i,
					      &bus_monitor_subscriptions[i])) {
			check(false, "subscribe bus method monitors");
			goto out;
		}
		if (i) {
			((ipcbus_sub *)bus_monitor_subscriptions[i])->cred.uid =
				1234;
			((ipcbus_sub *)bus_monitor_subscriptions[i])->read_ctx =
				(ipcbus_kread){ .uid = 1234,
						.gid = 1234,
						.pid = 42,
						.tgid = 42 };
		}
	}
	check(bus_list_contains("List", path, 0) == 1 &&
		      bus_list_contains("ListPage", path, 0) == 1,
	      "privileged bus enumeration includes sensor objects");
	check(receive_monitor(bus_monitors[0]) == 1 &&
		      receive_monitor(bus_monitors[1]) == 0,
	      "privileged bus enumeration is hidden from unprivileged monitors");
	check(bus_list_contains("List", path, 1234) == 0 &&
		      bus_list_contains("ListPage", path, 1234) == 0,
	      "unprivileged bus enumeration hides sensor object names");
	check(receive_sensor_name(names[0], path) == 1 &&
		      receive_sensor_name(names[1], path) == 0,
	      "sensor name changes are hidden from unprivileged subscriptions");
	const char *id = strrchr(path, '/');
	check(id && replay_contains(event_sequence, 0, id + 1) == 1,
	      "sensor registration emits a privileged uevent");
	check(id && replay_contains(public_sequence_before, 1234, id + 1) == 0,
	      "uevent replay hides sensor identity from unprivileged callers");
	check(replay_denied(1234),
	      "uevent replay denies callers without the admin role");
	kernel_uevent_flush();
	check(id && receive_event(events[0], id + 1, "add") == 1,
	      "sensor registration sends a privileged live uevent");
	check(id && receive_event(events[1], id + 1, "add") == 0 &&
		      receive_event(events[2], id + 1, "add") == 0 &&
		      receive_event(events[3], id + 1, "add") == 0,
	      "sensor live uevents hide identity from unprivileged subscribers");
	r = kernel_uevent("change", "/kernel/test/public-audience", "test",
			  "public-audience", "sensor-test", 0, NULL, 0);
	kernel_uevent_flush();
	check(!r && receive_event(events[0], "public-audience", "change") == 1 &&
		      receive_event(events[1], "public-audience", "change") == 1 &&
		      receive_event(events[0], "public-audience", "change") == 0 &&
		      receive_event(events[1], "public-audience", "change") == 0,
	      "public uevents reach each audience exactly once");
	int64_t privileged_before, privileged_after, public_before,
		public_after;
	bool sequences = uevent_sequence_as(0, &privileged_before) &&
			 uevent_sequence_as(1234, &public_before);
	r = kernel_uevent("change", "/kernel/sensor/test-hidden", "sensor",
			  "test-hidden", "sensor-test", 0, NULL, 0);
	sequences = sequences && !r &&
		    uevent_sequence_as(0, &privileged_after) &&
		    uevent_sequence_as(1234, &public_after);
	check(sequences && privileged_after == privileged_before + 1,
	      "privileged uevent sequence advances for a sensor event");
	check(sequences && public_after == public_before,
	      "unprivileged uevent sequence hides sensor events");
	uint64_t first_message = 0, last_message = 0;
	r = kernel_uevent("change", "/kernel/test/sequence", "test",
			  "sequence-before", "sensor-test", 0, NULL, 0);
	kernel_uevent_flush();
	bool messages = !r &&
			receive_event_sequence(events[1], "sequence-before",
					       &first_message);
	r = kernel_uevent("change", "/kernel/sensor/test-hidden", "sensor",
			  "test-hidden", "sensor-test", 0, NULL, 0);
	if (!r)
		r = kernel_uevent("change", "/kernel/test/sequence", "test",
				  "sequence-after", "sensor-test", 0, NULL, 0);
	kernel_uevent_flush();
	messages = messages && !r &&
		   receive_event_sequence(events[1], "sequence-after",
					  &last_message);
	check(messages && last_message == first_message + 1,
	      "unprivileged message sequence hides sensor events");
	int64_t public_cursor = 0;
	bool retained = uevent_sequence_as(1234, &public_cursor);
	if (retained)
		retained = !kernel_uevent("change", "/kernel/test/retention",
					  "test", "public-retained",
					  "sensor-test", 0, NULL, 0);
	for (unsigned i = 0; retained && i < 520; i++)
		retained = !kernel_uevent("change",
					  "/kernel/sensor/test-hidden",
					  "sensor", "test-hidden",
					  "sensor-test", 0, NULL, 0);
	check(retained && replay_contains(public_cursor, 1234,
					  "public-retained") == 1,
	      "private sensor events cannot evict public replay history");
	check(denied_property("/kernel/sensor", "Version") &&
		      denied_property("/kernel/sensor", "Types") &&
		      denied_property("/kernel/sensor", "Sensors") &&
		      denied_property("/kernel/sensor", "Count") &&
		      denied_property("/kernel/sensor", "Generation") &&
		      denied_method("/kernel/sensor", "ListPage") &&
		      denied_channel("/kernel/sensor", "Changed"),
	      "deny unprivileged sensor enumeration");
	check(denied_property(path, "Info") &&
		      denied_property(path, "Channels") &&
		      denied_property(path, "Modes") &&
		      denied_property(path, "MountMatrix") &&
		      denied_property(path, "State") &&
		      denied_method(path, "Read"),
	      "deny unprivileged sensor metadata and reads");
	check(denied_getter("/kernel/sensor", "Sensors") &&
		      denied_getter(path, "Info") &&
		      denied_getter(path, "MountMatrix") &&
		      denied_handler(path, "Read"),
	      "sensor access check rejects unprivileged callback credentials");
	check(denied_getter("/kernel/sensor", "Count") &&
		      denied_getter("/kernel/sensor", "Generation") &&
		      denied_handler("/kernel/sensor", "ListPage"),
	      "sensor collection callbacks use the common access check");
	if (!check(property(path, "Info", buffer, sizeof(buffer), &length),
		   "read sensor Info"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	data = ipcbus_view_string(ipcbus_view_get(root, "name"), NULL);
	check(data && !strcmp(data, "sensor-sim"),
	      "Info reports the provider name");
	if (!check(property(path, "Channels", buffer, sizeof(buffer), &length),
		   "read sensor Channels"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	channels_view = ipcbus_view_get(root, "channels");
	check(ipcbus_view_int(ipcbus_view_get(root, "generation"),
			      &generation) &&
		      generation == 1 && ipcbus_view_count(channels_view) == 2,
	      "Channels reports generation and metadata");
	ipcbus_view first_channel = ipcbus_view_at(channels_view, 0);
	ipcbus_view storage = ipcbus_view_get(first_channel, "storage");
	bool bit_flag = false;
	check(ipcbus_view_int(ipcbus_view_get(first_channel, "modifier"),
			      &value) &&
		      value == SENSOR_MODIFIER_AXIS_X &&
		      ipcbus_view_int(ipcbus_view_get(first_channel, "min"),
				      &value) &&
		      value == -100 &&
		      ipcbus_view_int(ipcbus_view_get(first_channel, "max"),
				      &value) &&
		      value == 100 &&
		      ipcbus_view_int(ipcbus_view_get(first_channel,
						      "resolution"),
				      &value) &&
		      value == 2,
	      "Channels reports modifiers and measurement bounds");
	check(ipcbus_view_int(ipcbus_view_get(storage, "bits"), &value) &&
		      value == 16 &&
		      ipcbus_view_int(ipcbus_view_get(storage, "real"),
				      &value) &&
		      value == 12 &&
		      ipcbus_view_int(ipcbus_view_get(storage, "shift"),
				      &value) &&
		      value == 1 &&
		      ipcbus_view_bool(ipcbus_view_get(storage, "signed"),
				       &bit_flag) &&
		      bit_flag &&
		      ipcbus_view_bool(ipcbus_view_get(storage, "be"),
				       &bit_flag) &&
		      bit_flag,
	      "Channels reports the sample storage layout");
	if (!check(property(path, "Modes", buffer, sizeof(buffer), &length),
		   "read sensor Modes"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	check(ipcbus_view_bool(ipcbus_view_get(root, "oneshot"), &oneshot) &&
		      oneshot,
	      "Modes enables one-shot reads");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "channels");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer, 0);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if (!check(!ipcbus_writer_finish(&writer, &data, &length),
		   "encode sensor Read request")) {
		ipcbus_writer_fini(&writer);
		goto out;
	}
	r = selftest_wait_call(NULL, path, "Read", data, length, reply,
			       sizeof(reply), &reply_length, &status, 0);
	ipcbus_writer_fini(&writer);
	if (!check(!r && !status, "read a native sensor sample through ipcbus"))
		goto out;
	check(receive_monitor(monitors[0]) == 1 &&
		      receive_monitor(monitors[1]) == 0,
	      "sensor method monitor respects sensor access check");
	check(sim.reads == 1, "ipcbus Read samples the provider only once");
	root = ipcbus_view_root(reply, reply_length, NULL);
	channels_view = ipcbus_view_get(root, "values");
	check(ipcbus_view_count(channels_view) == 1 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 0),
				      &value) &&
		      value == 321,
	      "ipcbus Read returns the provider value");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "channels");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer, 2);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if (!check(!ipcbus_writer_finish(&writer, &data, &length),
		   "encode invalid channel")) {
		ipcbus_writer_fini(&writer);
		goto out;
	}
	r = selftest_wait_call(NULL, path, "Read", data, length, reply,
			       sizeof(reply), &reply_length, &status, 0);
	ipcbus_writer_fini(&writer);
	check(!r && status == -ERANGE,
	      "invalid channel reports negative ERANGE");
	event_sequence = kernel_uevent_sequence();
	sensor_scale_changed(&sim.sensor, 0, (struct sensor_scale){ 3, 2 });
	check(id && replay_contains(event_sequence, 0, id + 1) == 1,
	      "scale changes emit a sensor uevent");
	if (!check(property(path, "Channels", buffer, sizeof(buffer), &length),
		   "read Channels after scale change"))
		goto out;
	root = ipcbus_view_root(buffer, length, NULL);
	channels_view = ipcbus_view_at(ipcbus_view_get(root, "channels"), 0);
	ipcbus_view scale = ipcbus_view_get(channels_view, "scale");
	check(ipcbus_view_int(ipcbus_view_get(root, "generation"),
			      &generation) &&
		      generation == 2 && ipcbus_view_count(scale) == 2 &&
		      ipcbus_view_int(ipcbus_view_at(scale, 0), &value) &&
		      value == 3 &&
		      ipcbus_view_int(ipcbus_view_at(scale, 1), &value) &&
		      value == 2,
	      "Channels reports the current scale and generation");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "channels");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer, 1);
	ipcbus_write_int(&writer, 0);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if (!check(!ipcbus_writer_finish(&writer, &data, &length),
		   "encode multi-channel Read")) {
		ipcbus_writer_fini(&writer);
		goto out;
	}
	r = selftest_wait_call(NULL, path, "Read", data, length, reply,
			       sizeof(reply), &reply_length, &status, 0);
	ipcbus_writer_fini(&writer);
	root = ipcbus_view_root(reply, reply_length, NULL);
	channels_view = ipcbus_view_get(root, "values");
	check(!r && !status && ipcbus_view_count(channels_view) == 2 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 0),
				      &value) &&
		      value == 84 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 1),
				      &value) &&
		      value == 481,
	      "Read returns scaled values in requested channel order");
	channels_view = ipcbus_view_get(root, "raw");
	check(!r && !status && ipcbus_view_count(channels_view) == 2 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 0),
				      &value) &&
		      value == 42 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 1),
				      &value) &&
		      value == 321,
	      "Read returns raw samples in requested channel order");
	check(sim.reads == 3, "multi-channel Read samples each channel once");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if (!check(!ipcbus_writer_finish(&writer, &data, &length),
		   "encode default Read")) {
		ipcbus_writer_fini(&writer);
		goto out;
	}
	r = selftest_wait_call(NULL, path, "Read", data, length, reply,
			       sizeof(reply), &reply_length, &status, 0);
	ipcbus_writer_fini(&writer);
	root = ipcbus_view_root(reply, reply_length, NULL);
	channels_view = ipcbus_view_get(root, "values");
	check(!r && !status && ipcbus_view_count(channels_view) == 2 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 0),
				      &value) &&
		      value == 481 &&
		      ipcbus_view_int(ipcbus_view_at(channels_view, 1),
				      &value) &&
		      value == 84 &&
		      ipcbus_view_int(ipcbus_view_get(root, "timestamp_ns"),
				      &value) &&
		      value > 0,
	      "default Read returns all channels and a timestamp");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "channels");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer, 0);
	ipcbus_write_int(&writer, 2);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if (!check(!ipcbus_writer_finish(&writer, &data, &length),
		   "encode invalid Read list")) {
		ipcbus_writer_fini(&writer);
		goto out;
	}
	r = selftest_wait_call(NULL, path, "Read", data, length, reply,
			       sizeof(reply), &reply_length, &status, 0);
	ipcbus_writer_fini(&writer);
	check(!r && status == -ERANGE && sim.reads == 5,
	      "validate every channel before sampling");
	if (!check(!sensor_sim_init(&named_first, channels, 2),
		   "create named sensor fixture"))
		goto out;
	named_first.sensor.name = "sensor-name-check";
	named_first.channels[0].flags |= SENSOR_CH_OUTPUT;
	if (!check(!sensor_sim_register(&named_first),
		   "register named sensor fixture"))
		goto out;
	if (property("/kernel/sensor", "Sensors", buffer, sizeof(buffer),
		     &length)) {
		root = ipcbus_view_root(buffer, length, NULL);
		for (size_t index = 0; index < ipcbus_view_count(root);
		     index++) {
			const char *candidate = ipcbus_view_string(
				ipcbus_view_at(root, index), NULL);
			if (candidate &&
			    strstr(candidate, "/sensor-name-check."))
				strlcpy(named_path, candidate,
					sizeof(named_path));
		}
	}
	check(named_path[0] && property(named_path, "Outputs", buffer,
					sizeof(buffer), &length),
	      "publish Outputs for a sensor with output channels");
	check(named_path[0] && denied_property_write(named_path, "Outputs"),
	      "deny unprivileged writes to sensor Outputs");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "0");
	ipcbus_write_int(&writer, 1234);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &data, &length);
	status = 0;
	if (!r && named_path[0])
		r = ipcbus_kproperty_write(named_path, "Outputs", data, length,
					   0, &status);
	check(!r && !status && named_first.raw[0] == 1234,
	      "writing Outputs dispatches the output channel");
	ipcbus_writer_fini(&writer);
	static const char *invalid_keys[] = {
		"", "00", "+0", "-1", "1", "2", "184467440737095516160"
	};
	for (unsigned index = 0; index < ARRAYLEN(invalid_keys); index++) {
		status = 0;
		r = write_output_test(named_path, invalid_keys[index], false,
				      true, &status);
		check(r == EINVAL && named_first.raw[0] == 1234,
		      "reject invalid output channel before writing any channel");
	}
	status = 0;
	r = write_output_test(named_path, "0", true, false, &status);
	check(r == EINVAL && named_first.raw[0] == 1234,
	      "reject non-integer output values");
	ipcbus_writer_init(&writer, request, sizeof(request));
	ipcbus_write_int(&writer, 5678);
	r = ipcbus_writer_finish(&writer, &data, &length);
	status = 0;
	if (!r)
		r = ipcbus_kproperty_write(named_path, "Outputs", data, length,
					   0, &status);
	check(r == EINVAL && named_first.raw[0] == 1234,
	      "reject an output request that is not a map");
	ipcbus_writer_fini(&writer);
	named_first.write_error = EIO;
	status = 0;
	r = write_output_test(named_path, "0", false, false, &status);
	check(r == EIO && named_first.raw[0] == 1234,
	      "propagate output provider failure");
	named_first.write_error = 0;
	check(property("/kernel/sensor/sensor-name-check.0", "Info", buffer,
		       sizeof(buffer), &length),
	      "start each sensor name at instance zero");
	if (!check(!sensor_sim_init(&named_second, channels, 2),
		   "create second named sensor fixture"))
		goto out;
	if (!check(!sensor_sim_dt_init(&named_dt, &named_second, false),
		   "create mount matrix DT fixture"))
		goto out;
	static const char matrix[] =
		"0\0-0.984807753012208\0-0.173648177666930\0"
		"1\0"
		"0\0"
		"0\0"
		"0\0"
		"0\0"
		"1";
	if (!check(!fdt_setprop(named_dt.tree, named_dt.provider.node,
				"mount-matrix", matrix, sizeof(matrix)),
		   "set fractional mount matrix"))
		goto out;
	named_dt.provider.node =
		fdt_path_offset(named_dt.tree, "/sensor-provider");
	named_second.dev->of = named_dt.provider;
	strlcpy(named_second.dev->id, "sensor-fixture-instance",
		sizeof(named_second.dev->id));
	named_second.sensor.name = "sensor-name-check";
	if (!check(!sensor_sim_register(&named_second),
		   "register second named sensor fixture"))
		goto out;
	check(property("/kernel/sensor/sensor-name-check.1", "Info", buffer,
		       sizeof(buffer), &length),
	      "number sensors with the same name separately");
	root = ipcbus_view_root(buffer, length, NULL);
	const char *driver_name =
		ipcbus_view_string(ipcbus_view_get(root, "driver"), NULL);
	const char *node_path =
		ipcbus_view_string(ipcbus_view_get(root, "of_node"), NULL);
	ipcbus_view linux_views = ipcbus_view_get(root, "linux");
	int64_t iio_index, hwmon_index;
	check(driver_name && !strcmp(driver_name, "sensor-sim") && node_path &&
		      !strcmp(node_path, "/sensor-provider") &&
		      ipcbus_view_int(ipcbus_view_get(linux_views, "iio"),
				      &iio_index) &&
		      ipcbus_view_int(ipcbus_view_get(linux_views, "hwmon"),
				      &hwmon_index) &&
		      iio_index == -1 && hwmon_index == -1,
	      "Info identifies the driver and firmware node and absent views");
	bool fractional_matrix = property("/kernel/sensor/sensor-name-check.1",
					  "MountMatrix", buffer, sizeof(buffer),
					  &length);
	if (fractional_matrix) {
		root = ipcbus_view_root(buffer, length, NULL);
		fractional_matrix =
			ipcbus_view_type(root) == IPCBUS_TYPE_ARRAY &&
			ipcbus_view_count(root) == 9 &&
			ipcbus_view_int(ipcbus_view_at(root, 1), &value) &&
			value == -984807 &&
			ipcbus_view_int(ipcbus_view_at(root, 2), &value) &&
			value == -173648;
	}
	check(fractional_matrix,
	      "publish fractional DT mount matrix in micro units");
	static const char invalid_matrix[] = "1\0"
					     "0\0"
					     "0\0"
					     "0\0"
					     "1\0"
					     "0\0"
					     "0\0"
					     "0\0"
					     "garbage";
	r = fdt_setprop(named_dt.tree, named_dt.provider.node, "mount-matrix",
			invalid_matrix, sizeof(invalid_matrix));
	if (!r)
		r = ipcbus_kproperty_get("/kernel/sensor/sensor-name-check.1",
					 "MountMatrix", buffer, sizeof(buffer),
					 &length, NULL);
	check(r == EINVAL, "reject malformed DT mount matrix");
	static const char overflow_matrix[] = "1\0"
					      "0\0"
					      "0\0"
					      "0\0"
					      "1\0"
					      "0\0"
					      "0\0"
					      "0\0"
					      "9223372036854.775808";
	r = fdt_setprop(named_dt.tree, named_dt.provider.node, "mount-matrix",
			overflow_matrix, sizeof(overflow_matrix));
	if (!r)
		r = ipcbus_kproperty_get("/kernel/sensor/sensor-name-check.1",
					 "MountMatrix", buffer, sizeof(buffer),
					 &length, NULL);
	check(r == ERANGE, "reject overflowing DT mount matrix values");
	static const char short_matrix[] = "1\0"
					   "0\0"
					   "0";
	r = fdt_setprop(named_dt.tree, named_dt.provider.node, "mount-matrix",
			short_matrix, sizeof(short_matrix));
	if (!r)
		r = ipcbus_kproperty_get("/kernel/sensor/sensor-name-check.1",
					 "MountMatrix", buffer, sizeof(buffer),
					 &length, NULL);
	check(r == EINVAL, "reject DT mount matrices with missing elements");
	if (!check(!sensor_sim_init(&named_device, channels, 2),
		   "create device id named sensor fixture"))
		goto out;
	named_device.sensor.name = "vendor,block@1234";
	check(!sensor_sim_register(&named_device) &&
		      property("/kernel/sensor/vendor_2cblock_401234.0", "Info",
			       buffer, sizeof(buffer), &length),
	      "publish a sensor named after a device id with its separators encoded");
out:
	sensor_sim_destroy(&named_device, NULL);
	sensor_sim_destroy(&named_second, &named_dt);
	sensor_sim_destroy(&named_first, NULL);
	if (watched)
		ipcbus_kmethod_destroy(watched);
	for (unsigned i = 0; i < ARRAYLEN(method_watchers); i++) {
		if (method_subscriptions[i])
			ipcbus_ksub_destroy(method_subscriptions[i]);
		if (method_watchers[i])
			ipcbus_kconn_destroy(method_watchers[i]);
	}
	for (unsigned i = 0; i < ARRAYLEN(bus_monitors); i++) {
		if (bus_monitor_subscriptions[i])
			ipcbus_ksub_destroy(bus_monitor_subscriptions[i]);
		if (bus_monitors[i])
			ipcbus_kconn_destroy(bus_monitors[i]);
	}
	if (bus_monitor_policy) {
		if (old_bus_policy)
			(void)ipcbus_policy_set("/bus", old_bus_uid,
						old_bus_gid);
		else
			(void)ipcbus_policy_remove("/bus");
	}
	for (unsigned i = 0; i < ARRAYLEN(monitors); i++) {
		if (monitor_subscriptions[i])
			ipcbus_ksub_destroy(monitor_subscriptions[i]);
		if (monitors[i])
			ipcbus_kconn_destroy(monitors[i]);
	}
	if (monitor_policy)
		(void)ipcbus_policy_remove(sensor_path);
	sensor_sim_destroy(&sim, NULL);
	for (unsigned i = 0; i < ARRAYLEN(events); i++) {
		if (subscriptions[i])
			ipcbus_ksub_destroy(subscriptions[i]);
		if (events[i])
			ipcbus_kconn_destroy(events[i]);
	}
	for (unsigned i = 0; i < ARRAYLEN(names); i++) {
		if (name_subscriptions[i])
			ipcbus_ksub_destroy(name_subscriptions[i]);
		if (names[i])
			ipcbus_kconn_destroy(names[i]);
	}
	log_info("sensor ipcbus self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(sensor_ipcbus, "sensor-ipcbus",
			 "Native sensor ipcbus objects", sensor_ipcbus_test,
			 SELFTEST_DEFAULT);

static ipcbus_kchannel *sensor_fixture_events;

static int sensor_fixture_change(ipcbus_kcall *call, void *private)
{
	struct sensor_sim *sim = private;
	ipcbus_writer writer;
	const void *data;
	size_t length;

	(void)call;
	sensor_scale_changed(&sim->sensor, 0, (struct sensor_scale){ 1, 1 });
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "SUBSYSTEM");
	ipcbus_write_string(&writer, "sensor");
	ipcbus_write_key(&writer, "ACTION");
	ipcbus_write_string(&writer, "change");
	ipcbus_write_key(&writer, "DEVPATH");
	ipcbus_write_string(&writer, "/system/test/sensor-tool-fixture.0");
	ipcbus_write_map_end(&writer);
	if (!writer.error &&
	    !ipcbus_writer_finish(&writer, &data, &length) && sensor_fixture_events)
		(void)ipcbus_kchannel_send(sensor_fixture_events, data, length);
	ipcbus_writer_fini(&writer);
	kernel_uevent_flush();
	return 0;
}

static int sensor_tool_fixture(void)
{
	static struct sensor_sim sim;
	static ipcbus_kmethod *change;
	static const struct sensor_channel_spec channels[] = {
		{ .type = SENSOR_TYPE_TEMPERATURE,
		  .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 },
		  .label = "fixture-temp" },
		{ .type = SENSOR_TYPE_ADC_RAW,
		  .flags = SENSOR_CH_RAW,
		  .scale = { 1, 1 },
		  .label = "fixture-count" },
	};
	int r = sensor_sim_init(&sim, channels, ARRAYLEN(channels));
	if (r)
		return r;
	sim.sensor.name = "sensor-tool-fixture";
	sim.raw[0] = 42500000;
	sim.raw[1] = 321;
	r = sensor_sim_register(&sim);
	if (!r)
		r = ipcbus_kchannel_create_mode("/system/test/sensor-fixture",
						"Events", 0444,
						&sensor_fixture_events);
	if (!r)
		r = ipcbus_kmethod_create_mode("/system/test/sensor-fixture",
					       "Change", 0, 0100,
					       sensor_fixture_change, &sim,
					       &change);
	if (r) {
		if (sensor_fixture_events)
			ipcbus_kchannel_destroy(sensor_fixture_events);
		sensor_fixture_events = NULL;
		sensor_sim_destroy(&sim, NULL);
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(sensor_tool, "sensor-tool-fixture",
			 "Sensor tool fixture", sensor_tool_fixture,
			 SELFTEST_EXPLICIT);
