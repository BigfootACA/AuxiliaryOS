// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-adb"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/time/timer.h>
#include <kernel/task/handoff.h>
#include <auxinstall/service.h>
#include "adb.h"

static adb_session *adb_find_session(adb_state *state, uint32_t local,
				     uint32_t remote, bool opening)
{
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &state->sessions[i];

		if (s->active && !s->stopped && s->local_id == local &&
		    (s->remote_id == remote || (opening && !s->remote_id)))
			return s;
	}
	return NULL;
}

#ifdef CONFIG_SELFTEST
static bool adb_unroot_test_hook_active;
static int adb_unroot_test_result;
static void adb_unroot_test_hook(adb_state *state, adb_session *account,
					 unsigned int index);
static void adb_unroot_test_notify(adb_state *state);
#endif

static adb_session *adb_find_closed_session(adb_state *state, uint32_t local,
					    uint32_t remote)
{
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &state->sessions[i];

		if (s->active && s->close_requested && s->local_id == local &&
		    s->remote_id == remote)
			return s;
	}
	return NULL;
}

int adb_protocol_authorized(adb_state *state)
{
	static const char banner[] =
		"device::ro.product.name=AuxiliaryOS;ro.product.model=AuxiliaryOS;"
		"ro.product.device=auxiliary;features=shell_v2;";
	int r = adb_queue_message(state, ADB_COMMAND_CNXN, ADB_PROTOCOL_VERSION,
				  ADB_MAX_PAYLOAD, banner, sizeof(banner));
	uintn_t flags;

	if (!r) {
		flags = spinlock_lock_irqsave(&state->tx_lock);
	#ifndef CONFIG_AUXINSTALL_ENFORCING
		state->root = false;
	#endif
		state->connected = true;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
	}
	return r;
}

bool adb_session_stopped(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool stopped = s->stopped || !state->configured ||
		       state->transport_error;

	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return stopped;
}

bool adb_session_stopped_by_unroot(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool stopped = s->stopped_by_unroot;

	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return stopped;
}

bool adb_session_close_requested(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool requested = s->close_requested;

	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return requested;
}

bool adb_session_input_pending(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool pending = s->consumed < s->received;

	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return pending;
}

void adb_session_input_closed(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);

	s->input_closed = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
}

static int adb_session_wait_timeout(adb_session *s, uintn_t *flags,
					uint64_t timeout_ms)
{
	adb_state *state = s->state;

	if (s->stopped || s->close_requested || !state->configured ||
	    state->transport_error)
		return ESHUTDOWN;
	/* A session waiting on the host must not hold up an OS handoff. */
	return sched_handoff_wait(&state->changed, &state->tx_lock, flags,
				 timeout_ms);
}

static int adb_session_wait(adb_session *s, uintn_t *flags)
{
	return adb_session_wait_timeout(s, flags, 0);
}

int adb_stream_read(adb_session *s, void *data, size_t capacity, size_t *used,
		    bool wait)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool acknowledge = false;
	int r = 0;

	*used = 0;
	while (!s->received && !s->stopped && state->configured &&
	       !state->transport_error) {
		if (!wait) {
			r = EAGAIN;
			goto out;
		}
		r = adb_session_wait(s, &flags);
		if (r)
			goto out;
	}
	if (s->stopped || !state->configured || state->transport_error) {
		r = ESHUTDOWN;
		goto out;
	}
	*used = MIN(capacity, s->received - s->consumed);
	memcpy(data, s->input + s->consumed, *used);
	s->consumed += *used;
	if (s->consumed == s->received) {
		s->received = s->consumed = 0;
		acknowledge = true;
	}
out:
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (acknowledge)
		r = adb_queue_message(state, ADB_COMMAND_OKAY, s->local_id,
				      s->remote_id, NULL, 0);
	return r;
}

int adb_stream_flush(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	int r = 0;
	uint64_t start = timer_read_milliseconds();

	while (s->waiting_ack && !r) {
		uint64_t elapsed = timer_read_milliseconds() - start;

		r = elapsed >= ADB_IO_TIMEOUT_MS ? ETIMEDOUT :
			adb_session_wait_timeout(s, &flags, ADB_IO_TIMEOUT_MS - elapsed);
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return r;
}

int adb_stream_submit(adb_session *s, const void *buffer, size_t length)
{
	adb_state *state = s->state;
	const uint8_t *data = buffer;
	size_t chunk;
	int r;

	while (length) {
		chunk = MIN(length, (size_t)state->peer_payload);
		r = adb_submit_wrte(s, data, chunk);
		if (r)
			return r;
		data += chunk;
		length -= chunk;
	}
	return 0;
}

int adb_stream_write(adb_session *s, const void *buffer, size_t length)
{
	int r = adb_stream_submit(s, buffer, length);
	return r ? r : adb_stream_flush(s);
}

void adb_session_stop(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags;

	if (!state)
		return;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->stopped = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	wait_queue_wake_all(&state->changed);
	if (s->worker) {
		if (!adb_worker_join(state, s->worker,
				     s->destination ?: "adbd-service"))
			return;
		s->worker = NULL;
	}
	if (__atomic_load_n(&state->worker_timeout, __ATOMIC_ACQUIRE))
		return;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->active = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(s->input);
	s->input = NULL;
	free(s->destination);
	s->destination = NULL;
	free(s->next_write);
	s->next_write = NULL;
}

bool adb_worker_join(adb_state *state, task *worker, const char *name)
{
	uint64_t deadline;

	if (!worker)
		return true;
	deadline = timer_read_milliseconds() + ADB_WORKER_JOIN_MS;
	for (;;) {
		bool exited;

		sched_lock_acquire();
		exited = (worker->state == TASK_ZOMBIE ||
			  worker->state == TASK_DEAD) && !worker->oncpu;
		sched_lock_release();
		if (exited)
			return !task_join(worker, NULL);
		if (timer_read_milliseconds() >= deadline)
			break;
		task_msleep(1);
	}
	if (state)
		__atomic_store_n(&state->worker_timeout, true, __ATOMIC_RELEASE);
	log_error("ADB worker %s did not stop within %u ms", name ?: "?",
		  ADB_WORKER_JOIN_MS);
	return false;
}

void adb_sessions_stop(adb_state *state)
{
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++)
		adb_session_stop(&state->sessions[i]);
}

/*
 * Ends the host connection without waiting for session workers: a worker can
 * outlive it, for example while its program ignores SIGKILL. Its slot is
 * reused once it has finished.
 */
void adb_protocol_reset(adb_state *state)
{
	uintn_t flags;

	state->challenge_pending = false;
	adb_auth_reset(state);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	state->connected = false;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	state->root = false;
#endif
	if (!state->next_local_id)
		state->next_local_id = 1;
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++)
		state->sessions[i].stopped = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	wait_queue_wake_all(&state->changed);
	(void)adb_reverse_reset(state);
}

/* The enforcing OPEN allow-list looks only at the length-delimited destination. */
bool adb_destination_allowed(const char *name, size_t length)
{
	static const char status_name[] = ADB_LOCAL_ABSTRACT AUXINSTALL_STATUS_ENDPOINT;
	static const char *const prefixes[] = {"shell:", "shell,", "exec:"};

	for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		size_t size = strlen(prefixes[i]);

		if (length >= size && !memcmp(name, prefixes[i], size))
			return true;
	}
	return length == sizeof(status_name) - 1 && !memcmp(name, status_name, length);
}

static int adb_handle_open(adb_state *state, uint32_t remote,
			   const void *payload, size_t length)
{
	const char *name = payload;
	adb_session *s = NULL;
	char *destination;
	uintn_t flags;
	int r;

	if (!remote || !length || !name)
		return EPROTO;
	if (length > ADB_DESTINATION_SIZE)
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
	/* Modern peers may omit the trailing NUL in OPEN. */
	if (!name[length - 1])
		length--;
	else if (state->peer_version < ADB_PROTOCOL_VERSION)
		length = 0;
	if (!length || memchr(name, 0, length))
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
#ifdef CONFIG_AUXINSTALL_ENFORCING
	if (!adb_destination_allowed(name, length))
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
#endif
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *candidate = &state->sessions[i];
		bool available;

		flags = spinlock_lock_irqsave(&state->tx_lock);
		available = (!candidate->active || candidate->finished) &&
				    !candidate->reserved &&
				    !__atomic_load_n(&state->worker_timeout,
						     __ATOMIC_ACQUIRE);
		if (available)
			candidate->reserved = true;

		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		if (available) {
			adb_session_stop(candidate);
			if (candidate->worker ||
			    __atomic_load_n(&state->worker_timeout, __ATOMIC_ACQUIRE)) {
				flags = spinlock_lock_irqsave(&state->tx_lock);
				candidate->reserved = false;
				spinlock_unlock_irqrestore(&state->tx_lock, flags);
				continue;
			}
			s = candidate;
			break;
		}
	}
	if (!s)
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
	destination = malloc(length + 1);

	if (!destination) {
		flags = spinlock_lock_irqsave(&state->tx_lock);
		s->reserved = false;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
	}
	memcpy(destination, name, length);
	destination[length] = '\0';
	flags = spinlock_lock_irqsave(&state->tx_lock);
	memzero(s, sizeof(*s));
	s->state = state;
	s->remote_id = remote;
	s->local_id = state->next_local_id++;
	if (!state->next_local_id)
		state->next_local_id = 1;
	s->active = true;
	s->destination = destination;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	s->root = state->root && (!strncmp(destination, "shell:", 6) ||
				!strncmp(destination, "shell,", 6) ||
				!strncmp(destination, "exec:", 5) ||
				!strcmp(destination, "sync:") ||
				!strncmp(destination, "reboot:", 7));
#endif
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	s->worker = task_create_kernel_ex("adbd-service", adb_service_worker, s,
					  TASK_PRIORITY_DEFAULT, false);
	if (!s->worker) {
		s->active = false;
		free(s->destination);
		s->destination = NULL;
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
	}
	if (!s->root) {
		r = adb_set_shell_identity(s->worker);
		if (!r && !adb_shell_identity_valid(s->worker))
			r = EPERM;
		if (r) {
			task_free(s->worker);
			s->worker = NULL;
			s->active = false;
			free(s->destination);
			s->destination = NULL;
			return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
						 NULL, 0);
		}
	}
	r = adb_queue_message(state, ADB_COMMAND_OKAY, s->local_id, remote,
			      NULL, 0);
	if (!r)
		r = task_start(s->worker);
	if (r) {
		task_free(s->worker);
		s->worker = NULL;
		s->active = false;
		free(s->destination);
		s->destination = NULL;
	}
	return r;
}

int adb_protocol_receive(adb_state *state, const adb_message *message,
			 const void *payload, size_t length)
{
	uint32_t command = usb_get_le32(&message->command);
	uint32_t remote = usb_get_le32(&message->arg0);
	uint32_t local = usb_get_le32(&message->arg1);
	adb_session *s;
	uint8_t *input = NULL;
	uint8_t *next = NULL;
	uint8_t *cancelled = NULL;
	size_t next_length = 0;
	uint32_t checksum = 0;
	uintn_t flags;
	bool defer_close_reply = false;
	int r = 0;

	if (command == ADB_COMMAND_CNXN) {
		adb_protocol_reset(state);
		if (remote < 0x01000000 || !local)
			return EPROTO;
		state->peer_version = MIN(remote, ADB_PROTOCOL_VERSION);
		state->peer_payload = MIN(local, ADB_MAX_PAYLOAD);
#if !defined(CONFIG_AUXINSTALL_ENFORCING) || defined(CONFIG_SELFTEST)
		if (state->no_auth)
			return adb_protocol_authorized(state);
#endif
		return adb_auth_challenge(state);
	}
	if (command == ADB_COMMAND_AUTH) {
		if (state->connected)
			return 0;
		if (!state->challenge_pending)
			return EACCES;
		if (remote == ADB_AUTH_SIGNATURE) {
			if (adb_auth_verify(state->token, payload, length)) {
				adb_auth_reset(state);
				state->challenge_pending = false;
				return adb_protocol_authorized(state);
			}
			if (payload && length == ADB_RSA_SIGNATURE_SIZE &&
			    state->auth_attempt_count < ARRAY_SIZE(state->auth_attempts)) {
				struct adb_auth_attempt *attempt =
					&state->auth_attempts[state->auth_attempt_count++];

				memcpy(attempt->token, state->token, sizeof(attempt->token));
				memcpy(attempt->signature, payload, sizeof(attempt->signature));
			}
			return adb_auth_challenge(state);
		}
		if (remote == ADB_AUTH_RSAPUBLICKEY)
			return adb_auth_offer(state, payload, length);
		return EACCES;
	}
	if (!state->connected)
		return EACCES;
	if (command == ADB_COMMAND_OPEN)
		return adb_handle_open(state, remote, payload, length);
	if (command == ADB_COMMAND_WRTE && length) {
		if (!payload || length > ADB_MAX_PAYLOAD)
			return EPROTO;
		input = malloc(length);
		if (!input)
			return ENOMEM;
		memcpy(input, payload, length);
	}
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s = adb_find_session(state, local, remote, command == ADB_COMMAND_OKAY ||
				     command == ADB_COMMAND_CLSE);
	if (!s) {
		if ((command == ADB_COMMAND_WRTE || command == ADB_COMMAND_OKAY) &&
		    adb_find_closed_session(state, local, remote)) {
			adb_session *closed = adb_find_closed_session(state, local, remote);

			if (command == ADB_COMMAND_WRTE)
				closed->state->late_writes_dropped++;
			if (command == ADB_COMMAND_WRTE)
				closed->late_writes_dropped++;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			free(input);
			return 0;
		}
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		free(input);
		return command == ADB_COMMAND_CLSE ?
			       0 :
			       adb_queue_message(state, ADB_COMMAND_CLSE, local,
						 remote, NULL, 0);
	}
	switch (command) {
	case ADB_COMMAND_OKAY:
		if (s->opening) {
			s->remote_id = remote;
			s->opening = false;
		}
		next = s->next_write;
		next_length = s->next_length;
		checksum = s->next_checksum;
		s->next_write = NULL;
		s->waiting_ack = next != NULL;
		break;
	case ADB_COMMAND_CLSE:
		s->opening = false;
		s->waiting_ack = false;
		cancelled = s->next_write;
		s->next_write = NULL;
		if (s->close_sent) {
			s->stopped = true;
			defer_close_reply = true;
		} else if (!s->finished && s->destination &&
		    (!strncmp(s->destination, "shell:", 6) ||
		     !strncmp(s->destination, "shell,", 6) ||
		     !strncmp(s->destination, "exec:", 5))) {
			s->close_requested = true;
			defer_close_reply = true;
		} else {
			s->stopped = true;
		}
		break;
	case ADB_COMMAND_WRTE:
		if (s->close_requested || s->input_closed || s->finished) {
			/* A late tail may still be drained; drop it if one is active. */
			if (s->finished || s->input_closed || s->received) {
				s->state->late_writes_dropped++;
				s->late_writes_dropped++;
			} else if (length) {
				uint8_t *previous = s->input;

				s->input = input;
				input = previous;
				s->received = length;
				s->consumed = 0;
			}
			break;
		}
		if (s->received) {
			r = EPROTO;
			break;
		}
		if (length) {
			uint8_t *previous = s->input;

			s->input = input;
			input = previous;
			s->received = length;
			s->consumed = 0;
		}
		break;
	default:
		r = ENOTSUP;
		break;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(cancelled);
	free(input);
	if (next) {
		r = adb_send_prepared(state, ADB_COMMAND_WRTE, local, remote,
				      next, next_length, next, checksum);
		if (r) {
			flags = spinlock_lock_irqsave(&state->tx_lock);
			s->waiting_ack = false;
			s->stopped = true;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
		}
	}
	wait_queue_wake_all(&state->changed);
	if (!r && command == ADB_COMMAND_CLSE && !defer_close_reply)
		return adb_queue_message(state, ADB_COMMAND_CLSE, local, remote,
					 NULL, 0);
	if (!r && command == ADB_COMMAND_WRTE && !length)
		return adb_queue_message(state, ADB_COMMAND_OKAY, local, remote,
					 NULL, 0);
	return r;
}

#if !defined(CONFIG_AUXINSTALL_ENFORCING) || defined(CONFIG_SELFTEST)
static int adb_account_service(adb_session *s, bool root)
{
	adb_state *state = s->state;
	struct {
		uint32_t local, remote;
	} closing[ADB_MAX_SESSIONS];
	unsigned int closing_indices[ADB_MAX_SESSIONS];
	unsigned int count = 0;
	const char *reply;
	uintn_t flags;

	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (s->stopped || !state->connected || !state->configured) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return ESHUTDOWN;
	}
	if (root && state->no_auth) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		reply = "adb root requires an authenticated transport\n";
		return adb_stream_write(s, reply, strlen(reply));
	}
#ifndef CONFIG_AUXINSTALL_ENFORCING
	state->root = root;
#endif
	if (!root) {
		for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
			adb_session *other = &state->sessions[i];

			if (!other->root || !other->active || other->finished || other->stopped)
				continue;
			other->reserved = true;
			other->stopped_by_unroot = true;
			other->stopped = true;
			closing[count].local = other->local_id;
			closing[count++].remote = other->remote_id;
			closing_indices[count - 1] = i;
		}
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
#ifdef CONFIG_SELFTEST
	if (adb_unroot_test_hook_active && count)
		adb_unroot_test_hook(state, s, closing_indices[0]);
#endif
	if (count)
		wait_queue_wake_all(&state->changed);
	for (unsigned int i = 0; i < count; i++)
		(void)adb_queue_message(state, ADB_COMMAND_CLSE, closing[i].local,
					closing[i].remote, NULL, 0);
	for (unsigned int i = 0; i < count; i++) {
		adb_session *other = &state->sessions[closing_indices[i]];
		uintn_t stop_flags;

		adb_session_stop(other);
		stop_flags = spinlock_lock_irqsave(&state->tx_lock);
		other->reserved = false;
		spinlock_unlock_irqrestore(&state->tx_lock, stop_flags);
	}
	reply = root ? "adbd is running as root\n" : "adbd is running as shell\n";
	return adb_stream_write(s, reply, strlen(reply));
}
#endif

#ifdef CONFIG_SELFTEST
static void adb_unroot_test_hook(adb_state *state, adb_session *account,
					 unsigned int index)
{
	adb_session *slot = &state->sessions[index];
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_OPEN),
		.arg0 = usb_cpu_to_le32(31),
	};

	/* Simulate the worker finishing between collection and stop/join. */
	slot->finished = true;
	adb_unroot_test_result = adb_protocol_receive(state, &message,
						      "shell:id", 9);
	account->stopped = true;
}

static void adb_unroot_test_notify(adb_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);

	if (state->tx_count) {
		state->tx_head = (state->tx_head + 1U) % ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
	}
	state->tx_active = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
}

int adb_protocol_test_unroot_reservation(adb_state *source)
{
	adb_state *state = zalloc(sizeof(*state));
	adb_session *slot;
	adb_session account = { 0 };
	int r;

	(void)source;
	if (!state)
		return ENOMEM;
	state->changed = (wait_queue)wait_queue_initiator("adbd-unroot-test");
	state->tx_notify = adb_unroot_test_notify;
	state->configured = state->connected = state->no_auth = true;
	state->peer_version = ADB_PROTOCOL_VERSION;
	state->peer_payload = 1024;
	spinlock_init(&state->tx_lock);
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		state->sessions[i].state = state;
		state->sessions[i].reserved = true;
	}
	slot = &state->sessions[0];
	slot->reserved = false;
	slot->active = true;
	slot->root = true;
	slot->local_id = 23;
	slot->remote_id = 29;
	slot->destination = strdup("exec:old");
	if (!slot->destination) {
		free(state);
		return ENOMEM;
	}
	account.state = state;
	account.active = true;
	account.local_id = 41;
	account.remote_id = 43;
	account.destination = "unroot:";
	adb_unroot_test_result = EIO;
	adb_unroot_test_hook_active = true;
	r = adb_account_service(&account, false);
	adb_unroot_test_hook_active = false;
	if (r != ESHUTDOWN || adb_unroot_test_result || slot->active ||
	    slot->reserved)
		r = EIO;
	else
		r = 0;
	adb_sessions_stop(state);
	free(state);
	return r;
}
#endif

int adb_service_worker(void *argument)
{
	adb_session *s = argument;
	adb_state *state = s->state;
	uintn_t flags;
	bool send_close;
	int r;

	if (adb_session_stopped(s))
		r = ESHUTDOWN;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	else if (!strcmp(s->destination, "root:"))
		r = adb_account_service(s, true);
	else if (!strcmp(s->destination, "unroot:"))
		r = adb_account_service(s, false);
#endif
	else if (!strncmp(s->destination, "tcp:", 4))
		r = adb_forward_service(s);
	else if (!strncmp(s->destination, ADB_LOCAL_ABSTRACT,
			  sizeof(ADB_LOCAL_ABSTRACT) - 1) ||
		 !strncmp(s->destination, ADB_LOCAL_FILESYSTEM,
			  sizeof(ADB_LOCAL_FILESYSTEM) - 1) ||
		 !strncmp(s->destination, ADB_LOCAL_RESERVED,
			  sizeof(ADB_LOCAL_RESERVED) - 1))
		r = adb_local_service(s);
	else if (!strncmp(s->destination, "reverse:", 8))
		r = adb_reverse_service(s);
	else if (!strcmp(s->destination, "sync:"))
		r = adb_sync_service(s);
	else
		r = adb_shell_service(s);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	send_close = !s->stopped && state->configured && !state->transport_error;
	if (send_close) {
		s->close_requested = true;
		s->input_closed = true;
		s->close_sent = true;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (send_close)
		(void)adb_queue_message(state, ADB_COMMAND_CLSE, s->local_id,
					s->remote_id, NULL, 0);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->finished = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	return r;
}
