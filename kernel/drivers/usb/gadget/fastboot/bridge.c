/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-fastboot-bridge"

#include <defines.h>
#include <errno.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>
#include <stdio.h>
#include <string.h>
#include "fastboot.h"

#define FASTBOOT_BRIDGE_PATH "/kernel/usb/gadget/fastboot"
#define FASTBOOT_BRIDGE_TIMEOUT_MS 30000U
#define FASTBOOT_BRIDGE_DATA_MAX 65536U
#define FASTBOOT_BRIDGE_PARTITION_MAX 32U
#define FASTBOOT_BRIDGE_NAME_MAX 64U
#define FASTBOOT_BRIDGE_GUID_MAX 37U

typedef struct fastboot_bridge {
	spinlock lock;
	wait_queue wait;
	ipcbus_kchannel *events;
	ipcbus_kmethod *claim, *release, *reply, *authorize;
	ipcbus_kwatch *watch;
	uint64_t owner_bus, next_id, pending_id;
	fastboot_session *session;
	char allow_names[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_NAME_MAX];
	char allow_guids[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_GUID_MAX];
	const char *allow_ptrs[FASTBOOT_BRIDGE_PARTITION_MAX];
	size_t allow_count;
	bool allow_set;
	int pending_status;
	char pending_code[8], pending_value[512];
	bool pending;
} fastboot_bridge;

static fastboot_bridge bridge = {
	.lock = spinlock_initiator,
	.wait = wait_queue_initiator("fastboot-bridge"),
};

static void bridge_owner_gone(uint64_t bus, void *private)
{
	fastboot_bridge *b = private;
	spinlock_lock(&b->lock);
	if (b->owner_bus == bus) {
		b->owner_bus = 0;
		if (!b->pending)
			b->pending_id = 0;
	}
	spinlock_unlock(&b->lock);
	wait_queue_wake_all(&b->wait);
}

static int bridge_answer(ipcbus_kcall *call, int status, const char *text)
{
	ipcbus_writer writer;
	const void *encoded;
	size_t encoded_length;
	int error;
	if (status < 0)
		return ipcbus_kcall_reply_error(call, text, text);
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "version");
	ipcbus_write_int(&writer, 1);
	if (text) {
		ipcbus_write_key(&writer, "path");
		ipcbus_write_string(&writer, text);
	}
	ipcbus_write_map_end(&writer);
	error = ipcbus_writer_finish(&writer, &encoded, &encoded_length);
	if (!error)
		error = ipcbus_kcall_reply(call, encoded, encoded_length);
	ipcbus_writer_fini(&writer);
	return error ? (error < 0 ? error : -error) : 0;
}

static bool name_valid(const char *name)
{
	if (!name || !name[0] || strlen(name) >= FASTBOOT_BRIDGE_NAME_MAX)
		return false;
	for (const char *p = name; *p; p++)
		if (*p == '/' || *p == ':' || *p == ' ' || *p == '\t' ||
		    *p == '\n' || *p == '\r')
			return false;
	return true;
}

static bool guid_valid(const char *guid)
{
	if (!guid)
		return true;
	if (strlen(guid) != FASTBOOT_BRIDGE_GUID_MAX - 1)
		return false;
	for (size_t i = 0; i < FASTBOOT_BRIDGE_GUID_MAX - 1; i++) {
		char c = guid[i];
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (c != '-') return false;
		} else if (!((c >= '0' && c <= '9') ||
			     (c >= 'a' && c <= 'f') ||
			     (c >= 'A' && c <= 'F'))) {
			return false;
		}
	}
	return true;
}

static int bridge_authorize(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	ipcbus_view request = ipcbus_kcall_request(call);
	ipcbus_view partitions = ipcbus_view_get(request, "partitions");
	char names[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_NAME_MAX];
	char guids[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_GUID_MAX];
	uint64_t bus = ipcbus_kcall_bus(call);
	uid_t uid;
	gid_t gid;
	char mode[16];
	int64_t version;
	size_t count;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid || !bus || bus != b->owner_bus)
		return -EACCES;
	if (!cmdline_get_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot"))
		return -EPERM;
	if (!ipcbus_view_int(ipcbus_view_get(request, "version"), &version) ||
	    version != 1 || ipcbus_view_type(partitions) != IPCBUS_TYPE_ARRAY)
		return -EINVAL;
	count = ipcbus_view_count(partitions);
	if (count > FASTBOOT_BRIDGE_PARTITION_MAX)
		return -E2BIG;
	for (size_t i = 0; i < count; i++) {
		ipcbus_view entry = ipcbus_view_at(partitions, i);
		const char *name, *guid;
		size_t length;
		if (ipcbus_view_type(entry) != IPCBUS_TYPE_MAP)
			return -EINVAL;
		name = ipcbus_view_string(ipcbus_view_get(entry, "name"), &length);
		if (!name_valid(name) || length >= FASTBOOT_BRIDGE_NAME_MAX)
			return -EINVAL;
		guid = ipcbus_view_string(ipcbus_view_get(entry, "guid"), NULL);
		if (!guid_valid(guid))
			return -EINVAL;
		for (size_t j = 0; j < i; j++)
			if (!strcmp(names[j], name))
				return -EEXIST;
		strcpy(names[i], name);
		strcpy(guids[i], guid ?: "");
	}
	spinlock_lock(&b->lock);
	if (b->session && (b->session->downloading || b->session->ready)) {
		spinlock_unlock(&b->lock);
		return -EBUSY;
	}
	for (size_t i = 0; i < count; i++) {
		strcpy(b->allow_names[i], names[i]);
		strcpy(b->allow_guids[i], guids[i]);
		b->allow_ptrs[i] = b->allow_names[i];
	}
	b->allow_count = count;
	b->allow_set = true;
	if (b->session)
		fastboot_session_authorize(b->session, b->allow_ptrs, count);
	spinlock_unlock(&b->lock);
	return bridge_answer(call, 0, FASTBOOT_BRIDGE_PATH);
}

static int bridge_claim(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uid_t uid;
	gid_t gid;
	uint64_t bus = ipcbus_kcall_bus(call);
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid || !bus)
		return -EACCES;
	spinlock_lock(&b->lock);
	if (b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EBUSY;
	}
	b->owner_bus = bus;
	spinlock_unlock(&b->lock);
	if (ipcbus_kcall_watch_bus(call, bridge_owner_gone, b, &b->watch)) {
		spinlock_lock(&b->lock);
		b->owner_bus = 0;
		spinlock_unlock(&b->lock);
		return -ECONNRESET;
	}
	return bridge_answer(call, 0, FASTBOOT_BRIDGE_PATH);
}

static int bridge_release(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t bus = ipcbus_kcall_bus(call);
	spinlock_lock(&b->lock);
	if (!bus || bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	b->owner_bus = 0;
	if (!b->pending)
		b->pending_id = 0;
	ipcbus_kwatch *watch = b->watch;
	b->watch = NULL;
	spinlock_unlock(&b->lock);
	ipcbus_kwatch_cancel(watch);
	wait_queue_wake_all(&b->wait);
	return 0;
}

static int bridge_reply(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	ipcbus_view request = ipcbus_kcall_request(call);
	uint64_t bus = ipcbus_kcall_bus(call);
	ipcbus_view id_view = ipcbus_view_get(request, "id");
	ipcbus_view status_view = ipcbus_view_get(request, "status");
	ipcbus_view code_view = ipcbus_view_get(request, "code");
	ipcbus_view value_view = ipcbus_view_get(request, "value");
	int64_t id, status;
	size_t length;
	const char *code, *value;
	if (bus != b->owner_bus || !ipcbus_view_int(id_view, &id) || id < 0 ||
		!ipcbus_view_int(status_view, &status) ||
		!(code = ipcbus_view_string(code_view, &length)) || length >= 8)
		return -EACCES;
	spinlock_lock(&b->lock);
	if (!b->pending_id || (uint64_t)id != b->pending_id) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	memcpy(b->pending_code, code, length);
	b->pending_code[length] = 0;
	b->pending_status = status < 0 ? (int)-status : (int)status;
	value = ipcbus_view_string(value_view, &length);
	if (value && length < sizeof(b->pending_value)) {
		memcpy(b->pending_value, value, length);
		b->pending_value[length] = 0;
	} else {
		b->pending_value[0] = 0;
	}
	b->pending = true;
	spinlock_unlock(&b->lock);
	wait_queue_wake_all(&b->wait);
	return 0;
}

static int bridge_deliver(fastboot_bridge *b, const char *kind,
			  const char *text, const void *data, size_t length,
			  uint64_t event_size, uint64_t id)
{
	ipcbus_writer writer;
	const void *encoded;
	size_t encoded_length;
	uint64_t owner;
	int error;
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	spinlock_lock(&b->lock);
	owner = b->owner_bus;
	spinlock_unlock(&b->lock);
	if (!owner)
		return ENOTCONN;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "version"); ipcbus_write_int(&writer, 1);
	ipcbus_write_key(&writer, "id"); ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "kind"); ipcbus_write_string(&writer, kind);
	if (text) {
		ipcbus_write_key(&writer, "text"); ipcbus_write_string(&writer, text);
	}
	if (data) {
		ipcbus_write_key(&writer, "data"); ipcbus_write_blob(&writer, data, length);
	}
	ipcbus_write_key(&writer, "size");
	ipcbus_write_int(&writer, (int64_t)event_size);
	ipcbus_write_map_end(&writer);
	error = ipcbus_writer_finish(&writer, &encoded, &encoded_length);
	if (!error)
		error = ipcbus_kchannel_send_to(b->events, owner, encoded, encoded_length);
	ipcbus_writer_fini(&writer);
	return error;
}

static int bridge_wait(fastboot_bridge *b, uint64_t id, char *value,
			size_t capacity);

static int bridge_request(fastboot_bridge *b, const char *kind,
			  const char *text, const void *data, size_t length,
			  uint64_t event_size, char *value, size_t capacity)
{
	uint64_t id;
	int error;
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	spinlock_lock(&b->lock);
	if (!b->owner_bus) {
		spinlock_unlock(&b->lock);
		return ENOTCONN;
	}
	if (b->pending_id) {
		spinlock_unlock(&b->lock);
		return EBUSY;
	}
	id = ++b->next_id;
	b->pending_id = id;
	spinlock_unlock(&b->lock);
	error = bridge_deliver(b, kind, text, data, length, event_size, id);
	if (error) {
		spinlock_lock(&b->lock);
		if (b->pending_id == id)
			b->pending_id = 0;
		spinlock_unlock(&b->lock);
		return error;
	}
	return bridge_wait(b, id, value, capacity);
}

static int bridge_wait(fastboot_bridge *b, uint64_t id, char *value,
			 size_t capacity)
{
	uint64_t deadline = timer_read_milliseconds() + FASTBOOT_BRIDGE_TIMEOUT_MS;
	for (;;) {
		uint64_t now;
		int error;
		spinlock_lock(&b->lock);
		if (b->pending && b->pending_id == id) {
			error = b->pending_status;
			if (value && capacity)
				strlcpy(value, b->pending_value, capacity);
			b->pending = false;
			b->pending_id = 0;
			spinlock_unlock(&b->lock);
			return error;
		}
		if (!b->owner_bus) {
			spinlock_unlock(&b->lock);
			return ENOTCONN;
		}
		now = timer_read_milliseconds();
		if (now >= deadline) {
			b->pending_id = 0;
			spinlock_unlock(&b->lock);
			return ETIMEDOUT;
		}
		error = wait_queue_wait_guarded_timeout(&b->wait, &b->lock,
							 deadline - now);
		spinlock_unlock(&b->lock);
		if (error && error != EINTR)
			return error;
	}
}

static int bridge_getvar(void *private, const char *name, char *value,
			 size_t capacity)
{
	fastboot_bridge *b = private;
	return bridge_request(b, "getvar", name, NULL, 0, 0, value, capacity);
}

static int bridge_download_begin(void *private, uint64_t size)
{
	return bridge_request(private, "download-begin", NULL, &size,
			      sizeof(size), size, NULL, 0);
}

static int bridge_download_data(void *private, const void *data, size_t length)
{
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	return bridge_request(private, "download-data", NULL, data, length,
			      length, NULL, 0);
}

static int bridge_download_end(void *private)
{
	return bridge_request(private, "download-end", NULL, NULL, 0, 0,
			      NULL, 0);
}

static int bridge_operation(void *private, const char *kind, const char *name)
{
	fastboot_bridge *b = private;
	return bridge_request(b, kind, name, NULL, 0, 0, NULL, 0);
}

static int bridge_flash(void *private, const char *name)
{
	return bridge_operation(private, "flash", name);
}

static int bridge_erase(void *private, const char *name)
{
	return bridge_operation(private, "erase", name);
}

static int bridge_reboot(void *private, const char *target)
{
	return bridge_operation(private, "reboot", target);
}

static int bridge_oem(void *private, const char *command, char *value,
		      size_t capacity)
{
	return bridge_request(private, "oem", command, NULL, 0, 0, value,
			      capacity);
}

static const fastboot_backend bridge_backend = {
	.getvar = bridge_getvar,
	.download_begin = bridge_download_begin,
	.download_data = bridge_download_data,
	.download_end = bridge_download_end,
	.flash = bridge_flash,
	.erase = bridge_erase,
	.reboot = bridge_reboot,
	.oem = bridge_oem,
	.private = &bridge,
};

const fastboot_backend *fastboot_bridge_backend(void)
{
	return &bridge_backend;
}

bool fastboot_bridge_claimed(void)
{
	bool claimed;
	spinlock_lock(&bridge.lock);
	claimed = bridge.owner_bus != 0;
	spinlock_unlock(&bridge.lock);
	return claimed;
}

void fastboot_bridge_bind_session(fastboot_session *session)
{
	if (!session)
		return;
	spinlock_lock(&bridge.lock);
	bridge.session = session;
	if (bridge.allow_set)
		fastboot_session_authorize(session, bridge.allow_ptrs,
					   bridge.allow_count);
	spinlock_unlock(&bridge.lock);
}

void fastboot_bridge_unbind_session(fastboot_session *session)
{
	spinlock_lock(&bridge.lock);
	if (bridge.session == session)
		bridge.session = NULL;
	spinlock_unlock(&bridge.lock);
}

static void fastboot_bridge_init(void)
{
	int error;
	error = ipcbus_kchannel_create_mode(FASTBOOT_BRIDGE_PATH, "Events", 0400,
						    &bridge.events);
	if (error) goto fail;
	error = ipcbus_kmethod_create_mode(FASTBOOT_BRIDGE_PATH, "Claim", 0, 0600,
						   bridge_claim, &bridge, &bridge.claim);
	if (error) goto fail;
	error = ipcbus_kmethod_create_mode(FASTBOOT_BRIDGE_PATH, "Release", 0, 0600,
						   bridge_release, &bridge, &bridge.release);
	if (error) goto fail;
	error = ipcbus_kmethod_create_mode(FASTBOOT_BRIDGE_PATH, "Reply", 0, 0600,
						   bridge_reply, &bridge, &bridge.reply);
	if (error) goto fail;
	error = ipcbus_kmethod_create_mode(FASTBOOT_BRIDGE_PATH, "Authorize", 0,
						   0600, bridge_authorize, &bridge,
						   &bridge.authorize);
	if (error) goto fail;
	return;
fail:
	log_error("fastboot bridge unavailable: %s", strerror(error));
}

REGISTER_TASK_INIT(fastboot_bridge_init);
