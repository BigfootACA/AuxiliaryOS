/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-fastboot-bridge"

#include <defines.h>
#include <errno.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/task/workqueue.h>
#include <kernel/time/timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fastboot.h"

#define FASTBOOT_BRIDGE_PATH "/kernel/usb/gadget/fastboot"
#define FASTBOOT_BRIDGE_TIMEOUT_MS 30000U
#define FASTBOOT_BRIDGE_FLASH_BASE_MS 120000U
#define FASTBOOT_BRIDGE_FLASH_PER_MIB_MS 60000U
#define FASTBOOT_BRIDGE_FLASH_MAX_MS 1800000U
#define FASTBOOT_BRIDGE_ERASE_TIMEOUT_MS 600000U
#define FASTBOOT_BRIDGE_STAGE_TIMEOUT_MS 60000U
#define FASTBOOT_BRIDGE_DATA_MAX 65536U
#define FASTBOOT_BRIDGE_PARTITION_MAX 32U
#define FASTBOOT_BRIDGE_NAME_MAX 64U
#define FASTBOOT_BRIDGE_GUID_MAX 37U

typedef struct fastboot_bridge {
	spinlock lock;
	wait_queue wait;
	ipcbus_kchannel *events;
	ipcbus_kmethod *claim, *recover, *release, *reply, *authorize, *progress, *abort;
	ipcbus_kwatch *watch;
	delayed_work stage_expiry_work;
	uint64_t owner_bus, owner_generation, next_id, pending_id;
	uint64_t stage_token, stage_generation, stage_deadline;
	fastboot_session *session;
	char allow_names[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_NAME_MAX];
	char allow_guids[FASTBOOT_BRIDGE_PARTITION_MAX][FASTBOOT_BRIDGE_GUID_MAX];
	const char *allow_ptrs[FASTBOOT_BRIDGE_PARTITION_MAX];
	size_t allow_count;
	bool allow_set;
	uint64_t progress_ms;
	int pending_status;
	char pending_code[8], pending_value[512], last_error[512];
	char pending_kind[16];
	bool pending, pending_cancelled, stage_expiry_deferred;
} fastboot_bridge;

static fastboot_bridge bridge = {
	.lock = spinlock_initiator,
	.wait = wait_queue_initiator("fastboot-bridge"),
};

static bool bridge_retire_locked(fastboot_bridge *, uint64_t *, uint64_t *,
				 bool);
static int bridge_deliver_to(fastboot_bridge *, uint64_t, uint64_t,
			     const char *, const char *, const void *, size_t,
			     uint64_t, uint64_t, uint64_t);

static void bridge_owner_gone(uint64_t bus, void *private)
{
	fastboot_bridge *b = private;
	uint64_t retired_bus = 0, generation = 0;
	ipcbus_kwatch *watch = NULL;
	bool active = false;
	spinlock_lock(&b->lock);
	if (b->owner_bus == bus) {
		active = bridge_retire_locked(b, &retired_bus, &generation,
					      false);
		watch = b->watch;
		b->watch = NULL;
	}
	spinlock_unlock(&b->lock);
	if (watch)
		ipcbus_kwatch_cancel(watch);
	if (active && retired_bus)
		(void)bridge_deliver_to(b, retired_bus, generation,
					"download-abort", NULL, NULL, 0, 0, 0, 0);
	wait_queue_wake_all(&b->wait);
}

static bool bridge_authorized_caller(ipcbus_kcall *call)
{
	uint64_t bus = ipcbus_kcall_bus(call);
	const char *unit = ipcbus_kcall_role_unit(call);
	if (!bus)
		return false;
	if (ipcbus_kcall_role(call) == AUX_ROLE_SERVICE && unit &&
		!strcmp(unit, "fastboot-installd"))
		return true;
#ifdef CONFIG_SELFTEST
	{
		uid_t uid;
		gid_t gid;
		char mode[32];
		ipcbus_kcall_creds(call, &uid, &gid);
		(void)gid;
		if (!uid && cmdline_get_value(mode, sizeof(mode),
					     "fastboot_loopback_test") &&
			!strcmp(mode, "1"))
			return true;
		if (!uid && cmdline_get_value(mode, sizeof(mode),
					     "fastboot_selftest_mode") &&
			(!strcmp(mode, "wire-daemon") || !strcmp(mode, "formal")))
			return true;
	}
#endif
	return false;
}

static int bridge_answer(ipcbus_kcall *call, int status, const char *text,
			 uint64_t generation)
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
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)generation);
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
	if (!guid || !guid[0])
		return false;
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
	char mode[16];
	int64_t version;
	int64_t request_generation;
	size_t count;
	if (!bridge_authorized_caller(call) || bus != b->owner_bus)
		return -EACCES;
	if (!cmdline_get_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot"))
		return -EPERM;
	if (!ipcbus_view_int(ipcbus_view_get(request, "version"), &version) ||
	    version != 1 || ipcbus_view_type(partitions) != IPCBUS_TYPE_ARRAY)
		return -EINVAL;
	if (!ipcbus_view_int(ipcbus_view_get(request, "generation"),
			     &request_generation))
		return -EACCES;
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
		strcpy(guids[i], guid);
	}
	spinlock_lock(&b->lock);
	if (bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	if (request_generation != (int64_t)b->owner_generation) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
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
	return bridge_answer(call, 0, FASTBOOT_BRIDGE_PATH, 0);
}

static int bridge_claim(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t bus = ipcbus_kcall_bus(call);
	uint64_t generation;
	char mode[16];
	if (!bridge_authorized_caller(call) || !bus)
		return -EACCES;
	if (!cmdline_get_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot"))
		return -EPERM;
	spinlock_lock(&b->lock);
	if (b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EBUSY;
	}
	b->owner_bus = bus;
	generation = ++b->owner_generation;
	b->allow_set = false;
	b->allow_count = 0;
	b->progress_ms = 0;
	b->pending = false;
	b->pending_id = 0;
	b->pending_kind[0] = 0;
	b->pending_cancelled = false;
	if (b->session)
		fastboot_session_clear(b->session);
	spinlock_unlock(&b->lock);
	if (ipcbus_kcall_watch_bus(call, bridge_owner_gone, b, &b->watch)) {
		spinlock_lock(&b->lock);
		b->owner_bus = 0;
		b->owner_generation++;
		spinlock_unlock(&b->lock);
		return -ECONNRESET;
	}
	{
		int error = bridge_answer(call, 0, FASTBOOT_BRIDGE_PATH,
					  generation);
		if (error) {
			ipcbus_kwatch *watch = NULL;
			spinlock_lock(&b->lock);
			if (b->owner_bus == bus &&
			    b->owner_generation == generation) {
				b->owner_bus = 0;
				b->owner_generation++;
				b->allow_set = false;
				b->allow_count = 0;
				watch = b->watch;
				b->watch = NULL;
			}
			spinlock_unlock(&b->lock);
			if (watch)
				ipcbus_kwatch_cancel(watch);
		}
		return error;
	}
}

static int bridge_release(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t retired_bus = 0, retired_generation = 0;
	bool active = false;
	uint64_t bus = ipcbus_kcall_bus(call);
	int64_t generation;
	if (!bridge_authorized_caller(call))
		return -EACCES;
	if (!ipcbus_view_int(
		    ipcbus_view_get(ipcbus_kcall_request(call), "generation"),
		    &generation))
		return -EACCES;
	spinlock_lock(&b->lock);
	if (!bus || bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	if (generation != (int64_t)b->owner_generation) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	active = bridge_retire_locked(b, &retired_bus, &retired_generation,
				      true);
	ipcbus_kwatch *watch = b->watch;
	b->watch = NULL;
	spinlock_unlock(&b->lock);
	if (active && retired_bus)
		(void)bridge_deliver_to(b, retired_bus, retired_generation,
					"download-abort", NULL, NULL, 0, 0, 0, 0);
	ipcbus_kwatch_cancel(watch);
	wait_queue_wake_all(&b->wait);
	return 0;
}

static int bridge_recover(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t bus = ipcbus_kcall_bus(call);
	uint64_t generation;
	if (!bridge_authorized_caller(call))
		return -EACCES;
	spinlock_lock(&b->lock);
	if (!bus || b->owner_bus != bus) {
		spinlock_unlock(&b->lock);
		return -ENOTCONN;
	}
	generation = b->owner_generation;
	spinlock_unlock(&b->lock);
	return bridge_answer(call, 0, FASTBOOT_BRIDGE_PATH, generation);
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
	int64_t generation;
	size_t length;
	const char *code, *value;
	if (!bridge_authorized_caller(call))
		return -EACCES;
	if (bus != b->owner_bus || !ipcbus_view_int(id_view, &id) || id < 0 ||
		!ipcbus_view_int(status_view, &status) ||
		!(code = ipcbus_view_string(code_view, &length)) || length >= 8)
		return -EACCES;
	if (!ipcbus_view_int(ipcbus_view_get(request, "generation"),
			     &generation))
		return -EACCES;
	spinlock_lock(&b->lock);
	if (bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	if (generation != (int64_t)b->owner_generation) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	if (b->pending_cancelled) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	if (!b->pending_id || (uint64_t)id != b->pending_id) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	memcpy(b->pending_code, code, length);
	b->pending_code[length] = 0;
	b->pending_status = status < 0 ? (int)-status : (int)status;
	value = ipcbus_view_string(value_view, &length);
	if (value) {
		if (length >= sizeof(b->pending_value))
			length = sizeof(b->pending_value) - 1;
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

static int bridge_progress(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t bus = ipcbus_kcall_bus(call);
	int64_t generation;
	if (!bridge_authorized_caller(call) || bus != b->owner_bus)
		return -EACCES;
	if (!ipcbus_view_int(
		    ipcbus_view_get(ipcbus_kcall_request(call), "generation"),
		    &generation))
		return -EACCES;
	spinlock_lock(&b->lock);
	if (bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	if (generation != (int64_t)b->owner_generation) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	b->progress_ms = timer_read_milliseconds();
	spinlock_unlock(&b->lock);
	wait_queue_wake_all(&b->wait);
	return 0;
}

static int bridge_abort(ipcbus_kcall *call, void *private)
{
	fastboot_bridge *b = private;
	uint64_t bus = ipcbus_kcall_bus(call);
	uint64_t owner, generation_out;
	bool active = false;
	int64_t generation;
	if (!bridge_authorized_caller(call))
		return -EACCES;
	if (!ipcbus_view_int(
		    ipcbus_view_get(ipcbus_kcall_request(call), "generation"),
		    &generation))
		return -EACCES;
	spinlock_lock(&b->lock);
	if (bus != b->owner_bus) {
		spinlock_unlock(&b->lock);
		return -EACCES;
	}
	if (generation != (int64_t)b->owner_generation) {
		spinlock_unlock(&b->lock);
		return -ESTALE;
	}
	owner = b->owner_bus;
	generation_out = b->owner_generation;
	active = b->session && (b->session->downloading || b->session->ready);
	if (b->pending_id && !strncmp(b->pending_kind, "download-", 9))
		active = true;
	if (b->session)
		fastboot_session_clear(b->session);
	if (b->pending_id) {
		int64_t status = ECANCELED;
		b->pending = true;
		b->pending_status = (int)status;
		strlcpy(b->pending_code, "FAIL", sizeof(b->pending_code));
		strlcpy(b->pending_value, strerror(ECANCELED),
			sizeof(b->pending_value));
		b->pending_cancelled = true;
	}
	b->allow_set = false;
	b->allow_count = 0;
	b->progress_ms = 0;
	spinlock_unlock(&b->lock);
	if (active)
		(void)bridge_deliver_to(b, owner, generation_out,
					"download-abort", NULL, NULL, 0, 0, 0, 0);
	wait_queue_wake_all(&b->wait);
	return 0;
}

static int bridge_deliver_to(fastboot_bridge *b, uint64_t owner,
			     uint64_t generation, const char *kind,
			     const char *text, const void *data, size_t length,
			     uint64_t event_size, uint64_t id, uint64_t token)
{
	ipcbus_writer writer;
	const void *encoded;
	size_t encoded_length;
	int error;
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	if (!owner)
		return ENOTCONN;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "version"); ipcbus_write_int(&writer, 1);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)generation);
	ipcbus_write_key(&writer, "id"); ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "token");
	ipcbus_write_int(&writer, (int64_t)token);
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

static int bridge_deliver_request(fastboot_bridge *b, uint64_t owner,
				  uint64_t generation, const char *kind,
				  const char *text, const void *data,
				  size_t length, uint64_t event_size,
				  uint64_t id, uint64_t token)
{
	spinlock_lock(&b->lock);
	if (b->owner_bus != owner || b->owner_generation != generation) {
		spinlock_unlock(&b->lock);
		return ECONNRESET;
	}
	spinlock_unlock(&b->lock);
	return bridge_deliver_to(b, owner, generation, kind, text, data, length,
				 event_size, id, token);
}

static uint64_t bridge_stage_timeout_ms(void)
{
	uint64_t timeout = FASTBOOT_BRIDGE_STAGE_TIMEOUT_MS;
#ifdef CONFIG_SELFTEST
	char text[16], *end;
	unsigned long override;
	if (cmdline_get_value(text, sizeof(text),
			      "fastboot_bridge_stage_timeout_ms") &&
	    (override = strtoul(text, &end, 10)) >= 100 && !*end &&
	    override <= 60000)
		timeout = override;
#endif
	return timeout;
}

static void bridge_stage_after_request(fastboot_bridge *b)
{
	bool arm = false;
	spinlock_lock(&b->lock);
	if (b->stage_expiry_deferred) {
		b->stage_expiry_deferred = false;
		if (b->stage_token) {
			b->stage_deadline = timer_read_milliseconds() +
				bridge_stage_timeout_ms();
			arm = true;
		}
	}
	spinlock_unlock(&b->lock);
	if (arm)
		(void)mod_delayed_work(system_wq, &b->stage_expiry_work,
				       bridge_stage_timeout_ms());
}

static void bridge_stage_touch(fastboot_bridge *b, uint64_t token,
			       uint64_t generation)
{
	bool arm = false;
	spinlock_lock(&b->lock);
	if (b->stage_token == token && b->stage_generation == generation) {
		b->stage_expiry_deferred = false;
		b->stage_deadline = timer_read_milliseconds() +
			bridge_stage_timeout_ms();
		arm = true;
	}
	spinlock_unlock(&b->lock);
	if (arm)
		(void)mod_delayed_work(system_wq, &b->stage_expiry_work,
				       bridge_stage_timeout_ms());
}

static void bridge_stage_expire_work(work_struct *work)
{
	fastboot_bridge *b = container_of(to_delayed_work(work), fastboot_bridge,
					 stage_expiry_work);
	uint64_t owner = 0, generation = 0, token = 0;
	spinlock_lock(&b->lock);
	if (b->stage_token && b->stage_deadline &&
	    timer_read_milliseconds() >= b->stage_deadline) {
		if (b->pending_id) {
			b->stage_expiry_deferred = true;
		} else {
			owner = b->owner_bus;
			generation = b->stage_generation;
			token = b->stage_token;
			b->stage_token = 0;
			b->stage_generation = 0;
			b->stage_deadline = 0;
			b->stage_expiry_deferred = false;
		}
	}
	spinlock_unlock(&b->lock);
	if (owner && token)
		(void)bridge_deliver_to(b, owner, generation, "download-abort",
				NULL, NULL, 0, 0, 0, token);
	wait_queue_wake_all(&b->wait);
}

static bool bridge_retire_locked(fastboot_bridge *b, uint64_t *bus,
				 uint64_t *generation, bool keep_reply)
{
	fastboot_session *session = b->session;
	bool active = session && (session->downloading || session->ready);
	if (b->pending_id && !strncmp(b->pending_kind, "download-", 9))
		active = true;
	*bus = b->owner_bus;
	*generation = b->owner_generation;
	b->owner_bus = 0;
	b->owner_generation++;
	if (!keep_reply) {
		b->pending = false;
		b->pending_id = 0;
		b->pending_kind[0] = 0;
		b->pending_cancelled = false;
	}
	b->allow_set = false;
	b->allow_count = 0;
	b->progress_ms = 0;
	b->stage_token = 0;
	b->stage_generation = 0;
	b->stage_deadline = 0;
	b->stage_expiry_deferred = false;
	if (session)
		fastboot_session_clear(session);
	return active;
}

static int bridge_wait(fastboot_bridge *b, uint64_t id, const char *kind,
			uint64_t event_size, uint64_t generation, char *value,
			size_t capacity);

static uint64_t bridge_timeout_ms(const char *kind, uint64_t size)
{
	uint64_t timeout = FASTBOOT_BRIDGE_TIMEOUT_MS;
	uint64_t flash_base = FASTBOOT_BRIDGE_FLASH_BASE_MS;
	uint64_t erase_timeout = FASTBOOT_BRIDGE_ERASE_TIMEOUT_MS;
#ifdef CONFIG_SELFTEST
	char text[16], *end;
	unsigned long override;
	if (cmdline_get_value(text, sizeof(text), "fastboot_bridge_timeout_ms") &&
	    (override = strtoul(text, &end, 10)) >= 100 && !*end &&
	    override <= 60000) {
		timeout = override;
		flash_base = override;
		erase_timeout = override * 10U;
	}
#endif
	if (!strcmp(kind, "flash") || !strcmp(kind, "download-end")) {
		timeout = flash_base +
			(size >> 20) * FASTBOOT_BRIDGE_FLASH_PER_MIB_MS;
		if (timeout > FASTBOOT_BRIDGE_FLASH_MAX_MS)
			timeout = FASTBOOT_BRIDGE_FLASH_MAX_MS;
	} else if (!strcmp(kind, "erase"))
		timeout = erase_timeout;
	return timeout;
}

static void bridge_error(fastboot_bridge *b, const char *text)
{
	spinlock_lock(&b->lock);
	strlcpy(b->last_error, text ?: "", sizeof(b->last_error));
	spinlock_unlock(&b->lock);
}

static int bridge_request(fastboot_bridge *b, uint64_t token, uint64_t want_generation,
			  const char *kind,
			  const char *text, const void *data, size_t length,
			  uint64_t event_size, char *value, size_t capacity,
			  uint64_t *used_generation)
{
	uint64_t id;
	uint64_t generation;
	uint64_t owner;
	int error;
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	spinlock_lock(&b->lock);
	if (b->session && b->session->disconnecting) {
		spinlock_unlock(&b->lock);
		return ECONNRESET;
	}
	if (!b->owner_bus) {
		spinlock_unlock(&b->lock);
		return ENOTCONN;
	}
	if (want_generation &&
	    (b->owner_generation != want_generation || !b->owner_bus)) {
		spinlock_unlock(&b->lock);
		return ECONNRESET;
	}
	if (b->pending_id) {
		spinlock_unlock(&b->lock);
		return EBUSY;
	}
	id = ++b->next_id;
	owner = b->owner_bus;
	generation = b->owner_generation;
	if (used_generation)
		*used_generation = generation;
	b->pending_id = id;
	strlcpy(b->pending_kind, kind, sizeof(b->pending_kind));
	b->pending_cancelled = false;
	b->progress_ms = 0;
	spinlock_unlock(&b->lock);
	error = bridge_deliver_request(b, owner, generation, kind, text, data,
				       length, event_size, id, token);
	if (error) {
		spinlock_lock(&b->lock);
		if (b->pending_id == id) {
			b->pending_id = 0;
			b->pending_kind[0] = 0;
			b->pending_cancelled = false;
		}
		spinlock_unlock(&b->lock);
		return error;
	}
	error = bridge_wait(b, id, kind, event_size, generation, value, capacity);
	bridge_stage_after_request(b);
	return error;
}

static int bridge_wait(fastboot_bridge *b, uint64_t id, const char *kind,
			uint64_t event_size, uint64_t generation, char *value,
			size_t capacity)
{
	uint64_t deadline = timer_read_milliseconds() +
		bridge_timeout_ms(kind, event_size);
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
			b->pending_kind[0] = 0;
			b->pending_cancelled = false;
			spinlock_unlock(&b->lock);
			return error;
		}
		if (b->owner_generation != generation) {
			spinlock_unlock(&b->lock);
			return ECONNRESET;
		}
		if (!b->owner_bus) {
			spinlock_unlock(&b->lock);
			return ENOTCONN;
		}
		now = timer_read_milliseconds();
		if (b->progress_ms &&
		    b->progress_ms + bridge_timeout_ms(kind, event_size) > deadline)
			deadline = b->progress_ms +
				bridge_timeout_ms(kind, event_size);
		if (now >= deadline) {
			if (b->pending_id == id) {
				b->pending_id = 0;
				b->pending = false;
				b->pending_kind[0] = 0;
				b->pending_cancelled = false;
				b->progress_ms = 0;
			}
			spinlock_unlock(&b->lock);
			if (value && capacity && (!strcmp(kind, "flash") ||
						  !strcmp(kind, "erase")))
				strlcpy(value, "timeout: target state unknown",
					capacity);
			return ETIMEDOUT;
		}
		error = wait_queue_wait_guarded_timeout(&b->wait, &b->lock,
							 deadline - now);
		spinlock_unlock(&b->lock);
		if (error == ETIMEDOUT)
			continue;
		if (error && error != EINTR)
			return error;
	}
}

static int bridge_getvar(void *private, const char *name, char *value,
			 size_t capacity)
{
	fastboot_bridge *b = private;
	return bridge_request(b, 0, 0, "getvar", name, NULL, 0, 0, value,
			      capacity, NULL);
}

static int bridge_stage_generation(fastboot_bridge *b, uint64_t token,
				   uint64_t *generation)
{
	int error = 0;
	spinlock_lock(&b->lock);
	if (!b->owner_bus)
		error = ENOTCONN;
	else if (!b->stage_token || b->stage_token != token)
		error = ESTALE;
	else if (b->stage_deadline && !b->pending_id &&
		 timer_read_milliseconds() >= b->stage_deadline) {
		b->stage_token = 0;
		b->stage_generation = 0;
		b->stage_deadline = 0;
		b->stage_expiry_deferred = false;
		error = ESTALE;
	} else
		*generation = b->stage_generation;
	spinlock_unlock(&b->lock);
	return error;
}

static void bridge_clear_stage(fastboot_bridge *b, uint64_t token)
{
	spinlock_lock(&b->lock);
	if (!token || b->stage_token == token) {
		b->stage_token = 0;
		b->stage_generation = 0;
		b->stage_deadline = 0;
		b->stage_expiry_deferred = false;
	}
	spinlock_unlock(&b->lock);
}

static int bridge_download_begin(void *private, uint64_t size, uint64_t token)
{
	fastboot_bridge *b = private;
	uint64_t generation = 0;
	uint64_t stale_token = 0, stale_generation = 0, owner = 0;
	int error;
	spinlock_lock(&b->lock);
	if (!b->owner_bus) {
		spinlock_unlock(&b->lock);
		return ENOTCONN;
	}
	generation = b->owner_generation;
	if (b->stage_token) {
		stale_token = b->stage_token;
		stale_generation = b->stage_generation;
		owner = b->owner_bus;
	} else {
		b->stage_token = token;
		b->stage_generation = generation;
		b->stage_deadline = 0;
		b->stage_expiry_deferred = false;
	}
	spinlock_unlock(&b->lock);
	if (stale_token) {
		error = bridge_deliver_to(b, owner, stale_generation,
					  "download-abort", NULL, NULL, 0, 0, 0,
					  stale_token);
		if (error)
			return error;
		bridge_clear_stage(b, stale_token);
		spinlock_lock(&b->lock);
		if (b->owner_bus != owner ||
		    b->owner_generation != generation) {
			spinlock_unlock(&b->lock);
			return ECONNRESET;
		}
		b->stage_token = token;
		b->stage_generation = generation;
		spinlock_unlock(&b->lock);
	}
	error = bridge_request(b, token, generation, "download-begin", NULL,
			       &size, sizeof(size), size, NULL, 0, NULL);
	if (error == ENOTCONN || error == ECONNRESET || error == EBUSY) {
		spinlock_lock(&b->lock);
		if (b->stage_token == token) {
			b->stage_token = 0;
			b->stage_generation = 0;
			b->stage_deadline = 0;
		}
		spinlock_unlock(&b->lock);
	} else if (!error)
		bridge_stage_touch(b, token, generation);
	return error;
}

static int bridge_download_data(void *private, const void *data, size_t length,
				uint64_t token)
{
	fastboot_bridge *b = private;
	uint64_t generation;
	int error;
	if (length > FASTBOOT_BRIDGE_DATA_MAX)
		return E2BIG;
	error = bridge_stage_generation(b, token, &generation);
	if (error)
		return error;
	error = bridge_request(b, token, generation, "download-data", NULL,
			       data, length, length, NULL, 0, NULL);
	if (!error)
		bridge_stage_touch(b, token, generation);
	return error;
}

static int bridge_download_end(void *private, uint64_t token, uint64_t size)
{
	fastboot_bridge *b = private;
	uint64_t generation;
	int error = bridge_stage_generation(b, token, &generation);
	if (error)
		return error;
	error = bridge_request(b, token, generation, "download-end", NULL,
			       NULL, 0, size, NULL, 0, NULL);
	if (!error)
		bridge_stage_touch(b, token, generation);
	return error;
}

static int bridge_download_abort(void *private, uint64_t token)
{
	fastboot_bridge *b = private;
	uint64_t owner, generation;
	int error = 0;
	spinlock_lock(&b->lock);
	if (!b->stage_token || (token && b->stage_token != token)) {
		error = b->stage_token ? ESTALE : 0;
		spinlock_unlock(&b->lock);
		return error;
	}
	owner = b->owner_bus;
	generation = b->stage_generation;
	b->progress_ms = 0;
	spinlock_unlock(&b->lock);
	if (owner)
		error = bridge_deliver_to(b, owner, generation, "download-abort",
					  NULL, NULL, 0, 0, 0, token);
	if (!error)
		bridge_clear_stage(b, token);
	return error;
}

static int bridge_operation(void *private, const char *kind, const char *name,
			    uint64_t token, uint64_t size)
{
	fastboot_bridge *b = private;
	char value[512];
	uint64_t generation = 0;
	int error;
	value[0] = 0;
	if (token && (error = bridge_stage_generation(b, token, &generation)))
		return error;
	error = bridge_request(b, token, generation, kind, name, NULL, 0, size,
			       value, sizeof(value), NULL);
	if (!error && token)
		bridge_clear_stage(b, token);
	if (error)
		bridge_error(b, value[0] ? value : strerror(error));
	else
		bridge_error(b, "");
	return error;
}

static int bridge_flash(void *private, const char *name, uint64_t token,
			uint64_t size)
{
	return bridge_operation(private, "flash", name, token, size);
}

static int bridge_erase(void *private, const char *name)
{
	return bridge_operation(private, "erase", name, 0, 0);
}

static int bridge_reboot(void *private, const char *target)
{
	return bridge_operation(private, "reboot", target, 0, 0);
}

static int bridge_oem(void *private, const char *command, char *value,
		      size_t capacity, uint64_t token)
{
	fastboot_bridge *b = private;
	uint64_t generation = 0;
	int error;
	if (token && (error = bridge_stage_generation(b, token, &generation)))
		return error;
	error = bridge_request(b, token, generation, "oem", command, NULL, 0,
			       0, value, capacity, NULL);
	if (!error && token && !strncmp(command, "install-manifest", 16) &&
	    (command[16] == 0 || command[16] == ' ' || command[16] == '\t'))
		bridge_clear_stage(b, token);
	return error;
}

static const char *bridge_last_error(void *private)
{
	fastboot_bridge *b = private;
	return b->last_error;
}

static const fastboot_backend bridge_backend = {
	.getvar = bridge_getvar,
	.download_begin = bridge_download_begin,
	.download_data = bridge_download_data,
	.download_end = bridge_download_end,
	.download_abort = bridge_download_abort,
	.flash = bridge_flash,
	.erase = bridge_erase,
	.reboot = bridge_reboot,
	.oem = bridge_oem,
	.last_error = bridge_last_error,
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

static void bridge_session_lock(void *private)
{
	fastboot_bridge *b = private;
	spinlock_lock(&b->lock);
}

static void bridge_session_unlock(void *private)
{
	fastboot_bridge *b = private;
	spinlock_unlock(&b->lock);
}

int fastboot_bridge_bind_session(fastboot_session *session)
{
	if (!session)
		return EINVAL;
	spinlock_lock(&bridge.lock);
	if (bridge.session && bridge.session != session) {
		spinlock_unlock(&bridge.lock);
		return EBUSY;
	}
	bridge.session = session;
	session->lock = bridge_session_lock;
	session->unlock = bridge_session_unlock;
	session->lock_private = &bridge;
	spinlock_unlock(&bridge.lock);
	return 0;
}

void fastboot_bridge_unbind_session(fastboot_session *session)
{
	uint64_t owner = 0, generation = 0;
	spinlock_lock(&bridge.lock);
	if (bridge.session == session) {
		owner = bridge.owner_bus;
		generation = bridge.owner_generation;
		bridge.session = NULL;
		session->lock = NULL;
		session->unlock = NULL;
		session->lock_private = NULL;
		fastboot_session_clear(session);
		bridge.allow_set = false;
		bridge.allow_count = 0;
		bridge.stage_token = 0;
		bridge.stage_generation = 0;
		bridge.stage_deadline = 0;
		bridge.stage_expiry_deferred = false;
	}
	spinlock_unlock(&bridge.lock);
	if (owner)
		(void)bridge_deliver_to(&bridge, owner, generation, "session-reset",
				NULL, NULL, 0, 0, 0, 0);
}

void fastboot_bridge_cancel_session(fastboot_session *session)
{
	bool wake = false;
	if (!session)
		return;
	spinlock_lock(&bridge.lock);
	if (bridge.session == session) {
		session->disconnecting = true;
		if (bridge.pending_id) {
			bridge.pending = true;
			bridge.pending_status = ECANCELED;
			strlcpy(bridge.pending_code, "FAIL",
				sizeof(bridge.pending_code));
			strlcpy(bridge.pending_value, strerror(ECANCELED),
				sizeof(bridge.pending_value));
			bridge.pending_cancelled = true;
			bridge.progress_ms = 0;
			wake = true;
		}
	}
	spinlock_unlock(&bridge.lock);
	if (wake)
		wait_queue_wake_all(&bridge.wait);
}

static void fastboot_bridge_init(void)
{
	int error;
	delayed_work_init(&bridge.stage_expiry_work, bridge_stage_expire_work);
	error = ipcbus_kchannel_create_mode(FASTBOOT_BRIDGE_PATH, "Events", 0400,
						    &bridge.events);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Claim", 0, 0, 0600,
						   bridge_claim, &bridge, &bridge.claim);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Release", 0, 0, 0600,
						   bridge_release, &bridge, &bridge.release);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Recover", 0, 0,
					    0600, bridge_recover, &bridge,
					   &bridge.recover);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Reply", 0, 0, 0600,
						   bridge_reply, &bridge, &bridge.reply);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Authorize", 0, 0,
					    0600, bridge_authorize, &bridge,
						   &bridge.authorize);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Progress", 0, 0,
					    0600, bridge_progress, &bridge,
						   &bridge.progress);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_BRIDGE_PATH, "Abort", 0, 0,
					    0600, bridge_abort, &bridge,
						   &bridge.abort);
	if (error) goto fail;
	return;
fail:
	log_error("fastboot bridge unavailable: %s", strerror(error));
}

REGISTER_TASK_INIT(fastboot_bridge_init);
