// SPDX-License-Identifier: LGPL-3.0-or-later
#include <kernel/ns/capable.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <kernel/core/cmdline.h>
#include <kernel/crypt/hwrng.h>
#include <kernel/fs/filesystem.h>
#include <kernel/time/timer.h>
#include "adb.h"

int adb_auth_challenge(adb_state *state)
{
	int r;

	state->challenge_pending = false;
	r = hwrng_read_random(state->token, sizeof(state->token), true);
	if (r)
		return r;
	r = adb_queue_message(state, ADB_COMMAND_AUTH, ADB_AUTH_TOKEN, 0, state->token,
			      sizeof(state->token));
	if (!r)
		state->challenge_pending = true;
	return r;
}

static int adb_base64_value(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool adb_decode_key(const char *line, size_t length, uint8_t *key)
{
	uint32_t accumulator = 0;
	unsigned int bits = 0;
	size_t count = 0, at = 0;

	/* A 524-byte Android public key is exactly 700 base64 characters. */
	if (length < 700 || line[699] != '=' ||
	    (length > 700 && line[700] != ' ' && line[700] != '\t' &&
	     line[700] != '\r'))
		return false;
	for (; at < 699; at++) {
		int value = adb_base64_value(line[at]);

		if (value < 0)
			return false;
		accumulator = accumulator << 6 | value;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (count == ADB_RSA_KEY_SIZE)
				return false;
			key[count++] = accumulator >> bits;
		}
	}
	return count == ADB_RSA_KEY_SIZE && !(accumulator & 3);
}

bool adb_auth_verify(const uint8_t *token, const void *signature, size_t length)
{
	uint8_t key[ADB_RSA_KEY_SIZE];
	char *keys = NULL;
	file *fo = NULL;
	size_t size = 0, read = 0;
	bool valid = false;
	int r;

	if (length != ADB_RSA_SIGNATURE_SIZE || !signature)
		return false;
	r = file_open(NULL, &fo, "/etc/adb/adb_keys",
		      FILE_READ | FILE_NOFOLLOW);
	if (r || fo->type != FILE_NORMAL || file_get_size(fo, &size) || !size ||
	    size > 32768)
		goto done;
	keys = malloc(size);
	if (!keys)
		goto done;
	while (read < size) {
		size_t used = 0;

		r = file_read(fo, keys + read, size - read, &used);
		if (r || !used)
			goto done;
		read += used;
	}
	for (size_t at = 0; at < size;) {
		char *newline = memchr(keys + at, '\n', size - at);
		size_t line = newline ? (size_t)(newline - keys - at) :
					size - at;

		if (adb_decode_key(keys + at, line, key) &&
		    adb_rsa_verify(key, signature, token)) {
			valid = true;
			break;
		}
		at += line + 1;
	}
done:
	file_unref(fo);
	free(keys);
	return valid;
}

static uint64_t adb_auth_sequence;
static unsigned int adb_auth_instance;

static uint64_t adb_auth_timeout_ms(void)
{
	uint64_t timeout = ADB_AUTH_TIMEOUT_MS;
#ifdef CONFIG_SELFTEST
	char text[16], *end;
	unsigned long override;
	if (cmdline_get_value(text, sizeof(text), "adb_auth_timeout_ms") &&
	    (override = strtoul(text, &end, 10)) >= 100 && !*end &&
	    override <= 60000)
		timeout = override;
#endif
	return timeout;
}

static void adb_auth_changed(adb_state *state)
{
	uint64_t data[2];
	ipcbus_writer writer;
	const void *value;
	size_t length;

	if (!state->auth_events)
		return;
	ipcbus_writer_init(&writer, data, sizeof(data));
	ipcbus_write_null(&writer);
	if (!ipcbus_writer_finish(&writer, &value, &length))
		(void)ipcbus_kchannel_send(state->auth_events, value, length);
	ipcbus_writer_fini(&writer);
}

static void adb_auth_expire(work_struct *work)
{
	adb_state *state = container_of(to_delayed_work(work), adb_state, auth_timeout);
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool expired = state->auth_id && timer_read_milliseconds() >= state->auth_deadline;

	if (expired) {
		state->auth_id = 0;
		state->auth_key[0] = 0;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (expired)
		adb_auth_changed(state);
}

static void adb_auth_clear(adb_state *state, bool reset)
{
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool pending = state->auth_id != 0;

	state->auth_id = 0;
	state->auth_deadline = 0;
	state->auth_allow = false;
	if (reset) {
		state->auth_offered = false;
		state->auth_attempt_count = 0;
	}
	state->auth_key[0] = 0;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (pending)
		adb_auth_changed(state);
}

void adb_auth_reset(adb_state *state)
{
	adb_auth_clear(state, true);
}

void adb_auth_cancel(adb_state *state)
{
	adb_auth_clear(state, false);
}

int adb_auth_offer(adb_state *state, const void *payload, size_t length)
{
	const char *key = payload;
	uint8_t decoded[ADB_RSA_KEY_SIZE];
	uintn_t flags;
	bool changed = false;
	bool signed_key = false;

	if (!key || length < 701 || length > sizeof(state->auth_key) ||
	    key[length - 1] || memchr(key, 0, length - 1) ||
	    !adb_decode_key(key, length - 1, decoded) || decoded[0] != 64 ||
	    decoded[1] || decoded[2] || decoded[3])
		return EINVAL;
	for (unsigned int i = 0; i < state->auth_attempt_count; i++) {
		const struct adb_auth_attempt *attempt = &state->auth_attempts[i];

		if (adb_rsa_verify(decoded, attempt->signature, attempt->token)) {
			signed_key = true;
			break;
		}
	}
	if (!signed_key)
		return EACCES;
	for (size_t i = 700; i < length - 1; i++)
		if ((unsigned char)key[i] < 32 || (unsigned char)key[i] > 126)
			return EINVAL;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (!state->configured) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return ESHUTDOWN;
	}
	/* A host cannot replace a question that is already on screen. */
	if (!state->auth_offered) {
		state->auth_offered = true;
		memcpy(state->auth_key, key, length);
		state->auth_id = __atomic_add_fetch(&adb_auth_sequence, 1,
						  __ATOMIC_RELAXED);
			state->auth_deadline = timer_read_milliseconds() +
				adb_auth_timeout_ms();
		changed = true;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (changed) {
		(void)mod_delayed_work(system_wq, &state->auth_timeout, ADB_AUTH_TIMEOUT_MS);
		adb_auth_changed(state);
	}
	return 0;
}

/* Only the kernel and the capless usbd service may drive the approval. */
static bool adb_auth_caller_allowed(const ipcbus_kcall *call)
{
	ipcbus_kread caller;
	const char *unit;

	ipcbus_kcall_read(call, &caller);
	unit = ipcbus_kcall_role_unit(call);
	return caller.kernel ||
	       (caller.uid == IPCBUS_UID_USBD && unit && !strcmp(unit, "usbd"));
}

static int adb_auth_pending(ipcbus_kcall *call, void *priv)
{
	adb_state *state = priv;
	char key[sizeof(state->auth_key)];
	uint64_t id, remaining, now = timer_read_milliseconds(), data[160];
	bool expired;
	uintn_t flags;
	ipcbus_writer writer;
	const void *value;
	size_t length;
	int r;

	if (!adb_auth_caller_allowed(call))
		return -EACCES;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	expired = state->auth_id && now >= state->auth_deadline;
	if (expired) {
		state->auth_id = 0;
		state->auth_key[0] = 0;
	}
	id = state->auth_id;
	remaining = id ? state->auth_deadline - now : 0;
	memcpy(key, state->auth_key, sizeof(key));
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (expired)
		adb_auth_changed(state);
	ipcbus_writer_init(&writer, data, sizeof(data));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id");
	ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "remaining");
	ipcbus_write_int(&writer, remaining);
	ipcbus_write_key(&writer, "key");
	ipcbus_write_string(&writer, id ? key : "");
	ipcbus_write_key(&writer, "transport");
	ipcbus_write_string(&writer, state->tx_notify ? "tcp" : "usb");
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &value, &length);
	if (!r)
		r = ipcbus_kcall_reply(call, value, length);
	ipcbus_writer_fini(&writer);
	return -r;
}

static int adb_auth_authorize(ipcbus_kcall *call, void *priv)
{
	adb_state *state = priv;
	ipcbus_view value = ipcbus_kcall_request(call);
	int64_t id;
	bool allow;
	uintn_t flags;

	if (!adb_auth_caller_allowed(call))
		return -EACCES;
	if (!ipcbus_view_int(ipcbus_view_get(value, "id"), &id) || id <= 0 ||
	    !ipcbus_view_bool(ipcbus_view_get(value, "allow"), &allow))
		return -EINVAL;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (state->auth_id != (uint64_t)id || !state->configured ||
	    timer_read_milliseconds() >= state->auth_deadline) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return -ESTALE;
	}
	state->auth_id = 0;
	state->auth_deadline = 0;
	state->auth_key[0] = 0;
	state->auth_allow = allow;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	adb_auth_changed(state);
	complete(&state->rx_ready);
	wait_queue_wake_all(&state->changed);
	return 0;
}

bool adb_auth_take(adb_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool allow = state->auth_allow && state->configured;

	state->auth_allow = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return allow;
}

int adb_auth_init(adb_state *state)
{
	char *path = state->auth_path;
	int r;

	INIT_DELAYED_WORK(&state->auth_timeout, adb_auth_expire);

	snprintf(path, sizeof(state->auth_path), "/kernel/usb/adb/%u",
		 __atomic_add_fetch(&adb_auth_instance, 1, __ATOMIC_RELAXED));
	r = ipcbus_kchannel_create_mode(path, "Changed", IPCBUS_SYSTEM_ONLY | 0444, &state->auth_events);
	if (!r)
		r = ipcbus_kmethod_create_service(path, "Pending", "usbd", adb_auth_pending,
						state, &state->auth_pending_method);
	if (!r)
		r = ipcbus_kmethod_create_service(path, "Authorize", "usbd", adb_auth_authorize,
						state, &state->auth_authorize_method);
	if (!r)
		r = ipcbus_kmethod_set_perm(state->auth_pending_method,
					   IPCBUS_UID_USBD, IPCBUS_GROUP_USBD,
					   0700, NULL, 0);
	if (!r)
		r = ipcbus_kmethod_set_perm(state->auth_authorize_method,
					   IPCBUS_UID_USBD, IPCBUS_GROUP_USBD,
					   0700, NULL, 0);
	return r;
}

void adb_auth_destroy(adb_state *state)
{
	if (state->auth_timeout.work.func)
		(void)cancel_delayed_work_sync(&state->auth_timeout);
	ipcbus_kmethod_destroy(state->auth_authorize_method);
	ipcbus_kmethod_destroy(state->auth_pending_method);
	ipcbus_kchannel_destroy(state->auth_events);
	state->auth_authorize_method = NULL;
	state->auth_pending_method = NULL;
	state->auth_events = NULL;
}
