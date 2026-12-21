/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-fastboot-loopback"

#include <defines.h>
#include <errno.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/ipc/ipcbus.h>
#include <stdlib.h>
#include <string.h>
#include "fastboot.h"

#define FASTBOOT_LOOPBACK_PATH "/test/usb/fastboot"
#define FASTBOOT_LOOPBACK_DATA_MAX 65536U

typedef struct fastboot_loopback {
	spinlock lock;
	ipcbus_kchannel *replies;
	ipcbus_kmethod *start, *inject, *abort, *discard, *stop;
	fastboot_session session;
	bool initialized, poisoned;
} fastboot_loopback;

static fastboot_loopback loopback = {
	.lock = spinlock_initiator,
};

#ifdef CONFIG_SELFTEST
static unsigned loopback_discard_failures, loopback_abort_failures;
#endif

static int loopback_reply(void *private, const char *reply, size_t length)
{
	ipcbus_writer writer;
	const void *encoded;
	size_t encoded_length;
	int error;
	(void)private;
	(void)length;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "reply");
	ipcbus_write_string(&writer, reply);
	ipcbus_write_map_end(&writer);
	error = ipcbus_writer_finish(&writer, &encoded, &encoded_length);
	if (!error)
		error = ipcbus_kchannel_send_to(loopback.replies, 0, encoded,
						encoded_length);
	ipcbus_writer_fini(&writer);
	return error;
}

static int loopback_start(ipcbus_kcall *call, void *private)
{
	uid_t uid;
	gid_t gid;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	spinlock_lock(&loopback.lock);
	if (loopback.initialized) {
		spinlock_unlock(&loopback.lock);
		if (fastboot_session_discard(&loopback.session))
			return -EBUSY;
		spinlock_lock(&loopback.lock);
		fastboot_bridge_unbind_session(&loopback.session);
		loopback.initialized = false;
		loopback.poisoned = false;
	}
	fastboot_session_init(&loopback.session, fastboot_bridge_backend(), true,
			      loopback_reply, NULL);
	if (fastboot_bridge_bind_session(&loopback.session)) {
		spinlock_unlock(&loopback.lock);
		return -EBUSY;
	}
	loopback.initialized = true;
	spinlock_unlock(&loopback.lock);
	return 0;
}

static int loopback_inject(ipcbus_kcall *call, void *private)
{
	ipcbus_view request = ipcbus_kcall_request(call);
	size_t length, done;
	const void *data;
	bool ready, poisoned;
	uid_t uid;
	gid_t gid;
	int error;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	data = ipcbus_view_blob(ipcbus_view_get(request, "data"), &length);
	if (!data || !length)
		return -EINVAL;
	spinlock_lock(&loopback.lock);
	ready = loopback.initialized;
	poisoned = loopback.poisoned;
	spinlock_unlock(&loopback.lock);
	if (!ready || poisoned)
		return -ENOTCONN;
	if (!loopback.session.downloading)
		error = fastboot_command(&loopback.session, data, length);
	else
		for (done = 0, error = 0; done < length && !error; ) {
			size_t part = length - done < FASTBOOT_LOOPBACK_DATA_MAX ?
				length - done : FASTBOOT_LOOPBACK_DATA_MAX;
			error = fastboot_data(&loopback.session,
					      (const uint8_t *)data + done, part);
			done += part;
		}
	return error ? -error : 0;
}

static int loopback_abort(ipcbus_kcall *call, void *private)
{
	uid_t uid;
	gid_t gid;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	spinlock_lock(&loopback.lock);
	if (!loopback.initialized || loopback.poisoned) {
		spinlock_unlock(&loopback.lock);
		return -ENOTCONN;
	}
	spinlock_unlock(&loopback.lock);
#ifdef CONFIG_SELFTEST
	if (loopback_abort_failures) {
		loopback_abort_failures--;
		return -EIO;
	}
#endif
	return -fastboot_session_abort(&loopback.session);
}

static int loopback_discard(ipcbus_kcall *call, void *private)
{
	uid_t uid;
	gid_t gid;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	spinlock_lock(&loopback.lock);
	if (!loopback.initialized || loopback.poisoned) {
		spinlock_unlock(&loopback.lock);
		return -ENOTCONN;
	}
	spinlock_unlock(&loopback.lock);
#ifdef CONFIG_SELFTEST
	if (loopback_discard_failures) {
		loopback_discard_failures--;
		return -EIO;
	}
#endif
	return -fastboot_session_discard(&loopback.session);
}

static int loopback_stop(ipcbus_kcall *call, void *private)
{
	int error;
	uid_t uid;
	gid_t gid;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	spinlock_lock(&loopback.lock);
	if (!loopback.initialized) {
		spinlock_unlock(&loopback.lock);
		return -ENOTCONN;
	}
	spinlock_unlock(&loopback.lock);
	error = fastboot_session_discard(&loopback.session);
	spinlock_lock(&loopback.lock);
	if (error) {
		loopback.poisoned = true;
		spinlock_unlock(&loopback.lock);
		return -error;
	}
	fastboot_bridge_unbind_session(&loopback.session);
	loopback.initialized = false;
	loopback.poisoned = false;
	spinlock_unlock(&loopback.lock);
	return 0;
}

static void fastboot_loopback_init(void)
{
	char enabled[8], failures[16];
	int error;
	if (!cmdline_get_value(enabled, sizeof(enabled), "fastboot_loopback_test") ||
	    strcmp(enabled, "1"))
		return;
#ifdef CONFIG_SELFTEST
	if (cmdline_get_value(failures, sizeof(failures),
			      "fastboot_discard_fail")) {
		char *end;
		unsigned long value = strtoul(failures, &end, 10);
		if (!*end)
			loopback_discard_failures = (unsigned)value;
	}
	if (cmdline_get_value(failures, sizeof(failures),
			      "fastboot_abort_fail")) {
		char *end;
		unsigned long value = strtoul(failures, &end, 10);
		if (!*end)
			loopback_abort_failures = (unsigned)value;
	}
#endif
	error = ipcbus_kchannel_create_mode(FASTBOOT_LOOPBACK_PATH, "Replies",
					    0400, &loopback.replies);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_LOOPBACK_PATH, "Start", 0, 0,
					    0600, loopback_start, &loopback,
					   &loopback.start);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_LOOPBACK_PATH, "Inject", 0, 0,
					    0600, loopback_inject, &loopback,
					   &loopback.inject);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_LOOPBACK_PATH, "Abort", 0, 0,
					    0600, loopback_abort, &loopback,
					   &loopback.abort);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_LOOPBACK_PATH, "Discard", 0, 0,
					    0600, loopback_discard, &loopback,
					   &loopback.discard);
	if (error) goto fail;
	error = ipcbus_kmethod_create_group(FASTBOOT_LOOPBACK_PATH, "Stop", 0, 0,
					    0600, loopback_stop, &loopback,
					   &loopback.stop);
	if (error) goto fail;
	return;
fail:
	log_error("fastboot loopback unavailable: %s", strerror(error));
}

REGISTER_TASK_INIT(fastboot_loopback_init);
