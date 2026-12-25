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
		"ro.product.device=auxiliary;features=shell_v2,delayed_ack;";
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

bool adb_session_stopped_locked(const adb_session *s)
{
	const adb_state *state = s->state;

	return s->stopped || s->stopped_by_unroot || !state->configured ||
	       state->transport_error;
}

bool adb_session_stopped(adb_session *s)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	bool stopped = adb_session_stopped_locked(s);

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
	bool pending = s->delayed_ack ? s->rx_used != 0 : s->consumed < s->received;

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

	if (adb_session_stopped_locked(s) || s->close_requested)
		return ESHUTDOWN;
	/* A session waiting on the host must not hold up an OS handoff. */
	return sched_handoff_wait(&state->changed, &state->tx_lock, flags,
				 timeout_ms);
}

static int adb_session_wait(adb_session *s, uintn_t *flags)
{
	return adb_session_wait_timeout(s, flags, 0);
}

static size_t adb_rx_packet_cost(size_t length)
{
	size_t cost = sizeof(adb_rx_packet) + length;
	size_t minimum = sizeof(adb_rx_packet) + ADB_DELAYED_RX_PACKET_COST;

	return MAX(cost, minimum);
}

static void adb_rx_packets_free(adb_rx_packet *packet)
{
	while (packet) {
		adb_rx_packet *next = packet->next;

		free(packet);
		packet = next;
	}
}

/* Whether what the host sent before it closed the stream is still handed on. */
static bool adb_session_drains(const adb_session *s)
{
	static const char *const services[] = {
		"shell:", "shell,", "exec:", "tcp:",
		ADB_LOCAL_ABSTRACT, ADB_LOCAL_FILESYSTEM, ADB_LOCAL_RESERVED,
	};

	if (s->finished || !s->destination)
		return false;
	for (size_t i = 0; i < sizeof(services) / sizeof(services[0]); i++)
		if (!strncmp(s->destination, services[i], strlen(services[i])))
			return true;
	return false;
}

static bool adb_delayed_feature(const char *banner, size_t length)
{
	static const char key[] = "features=";
	static const char feature[] = "delayed_ack";
	const char *end, *properties;

	if (!banner)
		return false;
	end = memchr(banner, 0, length);
	if (!end)
		end = banner + length;
	properties = memmem(banner, end - banner, "::", 2);
	if (!properties)
		return false;
	properties += 2;
	while (properties < end) {
		const char *next = memchr(properties, ';', end - properties);
		const char *stop = next ? next : end;

		if (stop - properties >= sizeof(key) - 1 &&
		    !memcmp(properties, key, sizeof(key) - 1)) {
			properties += sizeof(key) - 1;
			while (properties < stop) {
				const char *comma = memchr(properties, ',', stop - properties);
				const char *item = comma ? comma : stop;

				if (item - properties == sizeof(feature) - 1 &&
				    !memcmp(properties, feature, sizeof(feature) - 1))
					return true;
				properties = comma ? comma + 1 : stop;
			}
		}
		properties = next ? next + 1 : end;
	}
	return false;
}

static int adb_send_ready(adb_session *s, size_t used)
{
	uint32_t credit = usb_cpu_to_le32((uint32_t)used);

	return adb_queue_message(s->state, ADB_COMMAND_OKAY, s->local_id,
				 s->remote_id, s->delayed_ack ? &credit : NULL,
				 s->delayed_ack ? sizeof(credit) : 0);
}

uint32_t adb_delayed_window_locked(adb_state *state)
{
	size_t active = 0, available, reserve, window;

	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++)
		if (state->sessions[i].active)
			active++;
	if (state->delayed_rx_committed > ADB_DELAYED_RX_GLOBAL_SIZE)
		return 0;
	available = ADB_DELAYED_RX_GLOBAL_SIZE - state->delayed_rx_committed;
	reserve = (ADB_MAX_SESSIONS - active) * ADB_DELAYED_RX_MIN_WINDOW;
	if (available < reserve + ADB_DELAYED_RX_MIN_WINDOW)
		return 0;
	window = available - reserve;
	return (uint32_t)MIN((size_t)ADB_DELAYED_ACK_INITIAL, window);
}

/*
 * Without delayed acknowledgements, make the next queued write the input once the
 * last one is used up. Returns the buffer it replaces, for the caller to free.
 */
static uint8_t *adb_next_input_locked(adb_session *s)
{
	adb_state *state = s->state;
	adb_rx_packet *packet = s->rx_head;
	uint8_t *previous = s->input;

	if (s->delayed_ack || s->received || !packet)
		return NULL;
	s->rx_head = packet->next;
	if (!s->rx_head)
		s->rx_tail = NULL;
	s->rx_used -= packet->length;
	s->rx_allocated -= packet->accounted;
	state->delayed_rx_allocated -= packet->accounted;
	s->input = (uint8_t *)packet;
	s->consumed = offsetof(adb_rx_packet, data);
	s->received = s->consumed + packet->length;
	return previous;
}

int adb_stream_read(adb_session *s, void *data, size_t capacity, size_t *used,
		    bool wait)
{
	adb_state *state = s->state;
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	uint8_t *consumed = NULL;
	bool acknowledge = false;
	int r = 0;

	*used = 0;
	while (!(s->delayed_ack ? s->rx_used : s->received) &&
	       !adb_session_stopped_locked(s)) {
		if (!wait) {
			r = EAGAIN;
			goto out;
		}
		r = adb_session_wait(s, &flags);
		if (r)
			goto out;
	}
	if (adb_session_stopped_locked(s)) {
		r = ESHUTDOWN;
		goto out;
	}
	if (s->delayed_ack) {
		adb_rx_packet *packet = s->rx_head;
		size_t offset, remaining, copy_length;
		size_t credit = 0;
		uint32_t local = s->local_id, remote = s->remote_id;
		bool partial;

		if (!capacity) {
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			return 0;
		}
		offset = packet->offset;
		remaining = packet->length - offset;
		copy_length = MIN(capacity, remaining);
		partial = copy_length < remaining;
		s->rx_head = packet->next;
		if (!s->rx_head)
			s->rx_tail = NULL;
		*used = copy_length;
		s->rx_used -= copy_length;
		s->rx_credit_pending += copy_length;
		if (!partial) {
			if (s->rx_allocated >= packet->accounted)
				s->rx_allocated -= packet->accounted;
			if (state->delayed_rx_allocated >= packet->accounted)
				state->delayed_rx_allocated -= packet->accounted;
		}
		if (!s->rx_used || s->rx_credit_pending >= ADB_TX_BUFFER_SIZE) {
			credit = s->rx_credit_pending;
			s->rx_credit_pending = 0;
		}
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		memcpy(data, packet->data + offset, copy_length);
		if (partial) {
			packet->offset += copy_length;
			flags = spinlock_lock_irqsave(&state->tx_lock);
			if (s->active && !s->stopped && s->delayed_ack &&
			    s->local_id == local && s->remote_id == remote) {
				packet->next = s->rx_head;
				s->rx_head = packet;
				if (!s->rx_tail)
					s->rx_tail = packet;
				packet = NULL;
			} else if (s->active && s->local_id == local &&
				   s->remote_id == remote) {
				size_t left = remaining - copy_length;

				if (s->rx_used >= left)
					s->rx_used -= left;
				if (s->rx_allocated >= packet->accounted)
					s->rx_allocated -= packet->accounted;
				if (state->delayed_rx_allocated >= packet->accounted)
					state->delayed_rx_allocated -= packet->accounted;
			}
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
		}
		free(packet);
		return credit ? adb_send_ready(s, credit) : 0;
	}
	*used = MIN(capacity, s->received - s->consumed);
	memcpy(data, s->input + s->consumed, *used);
	s->consumed += *used;
	if (s->consumed == s->received) {
		s->received = s->consumed = 0;
		consumed = adb_next_input_locked(s);
		acknowledge = true;
	}
out:
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(consumed);
	if (acknowledge)
		r = adb_send_ready(s, 0);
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
	adb_rx_packet *packets;
	size_t packet_bytes;
	size_t rx_window;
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
	uint8_t *input;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->active = false;
	input = s->input;
	s->input = NULL;
	packets = s->rx_head;
	s->rx_head = s->rx_tail = NULL;
	packet_bytes = s->rx_allocated;
	s->rx_allocated = 0;
	rx_window = s->rx_window;
	s->rx_window = 0;
	s->rx_used = s->rx_credit_pending = 0;
	if (packet_bytes && state->delayed_rx_allocated >= packet_bytes)
		state->delayed_rx_allocated -= packet_bytes;
	if (rx_window && state->delayed_rx_committed >= rx_window)
		state->delayed_rx_committed -= rx_window;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(input);
	adb_rx_packets_free(packets);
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
	state->delayed_ack = false;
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

/* Give back the slot of a session whose worker never ran. */
static void adb_open_abort(adb_session *s)
{
	adb_state *state = s->state;
	size_t rx_window;
	uintn_t flags;

	if (s->worker)
		task_free(s->worker);
	s->worker = NULL;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->active = false;
	rx_window = s->rx_window;
	s->rx_window = 0;
	if (rx_window && state->delayed_rx_committed >= rx_window)
		state->delayed_rx_committed -= rx_window;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(s->destination);
	s->destination = NULL;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	if (s->root)
		adb_root_session_ended();
#endif
}

static int adb_handle_open(adb_state *state, uint32_t remote,
				   uint32_t send_bytes, const void *payload, size_t length)
{
	const char *name = payload;
	adb_session *s = NULL;
	char *destination;
	uintn_t flags;
	uint32_t tx_window = 0;
	int r;

	if (!remote || !length || !name)
		return EPROTO;
	/* Legacy peers may leave arg1 nonzero; only negotiated peers use it. */
	if (state->delayed_ack) {
		/* A zero or signed-negative window cannot make forward progress. */
		if (!send_bytes || send_bytes > INT32_MAX)
			return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
						 NULL, 0);
		tx_window = MIN(send_bytes, ADB_DELAYED_ACK_INITIAL);
	}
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
	s->delayed_ack = state->delayed_ack;
	s->tx_credit = s->tx_window = tx_window;
	if (s->delayed_ack) {
		s->rx_window = adb_delayed_window_locked(state);
		if (!s->rx_window) {
			s->reserved = false;
			s->active = false;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			free(destination);
			return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
		}
		state->delayed_rx_committed += s->rx_window;
	}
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
		adb_open_abort(s);
		return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
					 NULL, 0);
	}
	if (!s->root) {
		r = adb_set_shell_identity(s->worker);
		if (!r && !adb_shell_identity_valid(s->worker))
			r = EPERM;
		if (r) {
			adb_open_abort(s);
			return adb_queue_message(state, ADB_COMMAND_CLSE, 0, remote,
						 NULL, 0);
		}
	}
	r = adb_send_ready(s, s->rx_window);
	if (!r)
		r = task_start(s->worker);
	if (r)
		adb_open_abort(s);
	return r;
}

/*
 * Once a program on the host closes its end, adb there sends all that is left
 * without regard to the window, or to the acknowledgement of the write before.
 * Take that in as well, out of the space no window has reserved.
 */
static bool adb_rx_fits_locked(const adb_session *s, size_t length)
{
	size_t used = s->rx_used + s->rx_credit_pending;
	size_t limit = (size_t)s->rx_window + ADB_MAX_PAYLOAD;

	if ((s->delayed_ack && !s->rx_window) || length > ADB_MAX_PAYLOAD)
		return false;
	if (s->state->delayed_rx_committed < ADB_DELAYED_RX_GLOBAL_SIZE)
		limit += ADB_DELAYED_RX_GLOBAL_SIZE - s->state->delayed_rx_committed;
	return used <= limit && length <= limit - used;
}

/* The transport is the only producer and the service is the only reader. */
static int adb_receive_queued(adb_session *s, const void *payload,
				       size_t length, uintn_t *flags)
{
	adb_state *state = s->state;
	adb_rx_packet *packet;
	bool delayed = s->delayed_ack;
	size_t accounted;
	uint32_t local, remote;

	if (!length)
		return 0;
	if (!adb_rx_fits_locked(s, length))
		return EOVERFLOW;
	local = s->local_id;
	remote = s->remote_id;
	spinlock_unlock_irqrestore(&state->tx_lock, *flags);
#ifdef CONFIG_SELFTEST
	if (state->delayed_rx_pause)
		state->delayed_rx_pause(state, s);
#endif
	if (length > SIZE_MAX - sizeof(*packet))
		packet = NULL;
	else
		packet = malloc(sizeof(*packet) + length);
	if (!packet) {
		*flags = spinlock_lock_irqsave(&state->tx_lock);
		if (!s->active || s->stopped || s->delayed_ack != delayed ||
		    s->local_id != local || s->remote_id != remote)
			return 0;
		return ENOMEM;
	}
	packet->next = NULL;
	packet->offset = 0;
	packet->length = length;
	packet->accounted = accounted = adb_rx_packet_cost(length);
	memcpy(packet->data, payload, length);
	*flags = spinlock_lock_irqsave(&state->tx_lock);
	if (!s->active || s->stopped || s->delayed_ack != delayed ||
	    s->local_id != local || s->remote_id != remote) {
		spinlock_unlock_irqrestore(&state->tx_lock, *flags);
		free(packet);
		*flags = spinlock_lock_irqsave(&state->tx_lock);
		return 0;
	}
	if (!adb_rx_fits_locked(s, length) ||
	    accounted > ADB_DELAYED_RX_GLOBAL_SIZE -
			(state->delayed_rx_allocated <= ADB_DELAYED_RX_GLOBAL_SIZE ?
			 state->delayed_rx_allocated : ADB_DELAYED_RX_GLOBAL_SIZE)) {
		spinlock_unlock_irqrestore(&state->tx_lock, *flags);
		free(packet);
		*flags = spinlock_lock_irqsave(&state->tx_lock);
		return ENOMEM;
	}
	state->delayed_rx_allocated += accounted;
	s->rx_allocated += accounted;
	if (s->rx_tail)
		s->rx_tail->next = packet;
	else
		s->rx_head = packet;
	s->rx_tail = packet;
	s->rx_used += length;
	return 0;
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
	bool defer_close_reply = false, drain;
	bool close_delayed = false;
	size_t held = 0;
	uint32_t window = 0;
	int r = 0, dropped = 0;

	if (command == ADB_COMMAND_CNXN) {
		adb_protocol_reset(state);
		if (remote < 0x01000000 || !local)
			return EPROTO;
		state->peer_version = MIN(remote, ADB_PROTOCOL_VERSION);
		state->peer_payload = MIN(local, ADB_MAX_PAYLOAD);
		state->delayed_ack = adb_delayed_feature(payload, length);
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
		return adb_handle_open(state, remote, local, payload, length);
	if (command == ADB_COMMAND_WRTE && length &&
	    (!payload || length > ADB_MAX_PAYLOAD))
		return EPROTO;
	if (command == ADB_COMMAND_WRTE && length && !state->delayed_ack) {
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
			if (s->delayed_ack) {
				uint32_t window = length == sizeof(uint32_t) && payload ?
						  usb_get_le32(payload) : 0;

				/* The first reply to our OPEN carries the peer's window. */
				if (!window || window > INT32_MAX) {
					s->stopped = true;
					close_delayed = true;
					break;
				}
				s->tx_window = MIN(window, ADB_DELAYED_ACK_INITIAL);
				s->tx_credit = s->tx_window;
				break;
			}
		}
		if (s->delayed_ack) {
			if (length == sizeof(uint32_t) && payload) {
				uint32_t wire = usb_get_le32(payload);
				int64_t credit = wire;

				if (wire > INT32_MAX)
					credit -= (int64_t)UINT32_MAX + 1;
				if (credit > INT32_MAX || credit < INT32_MIN)
					break;
				if (credit > 0 &&
				    (credit > (int64_t)s->tx_window ||
				     s->tx_credit > (int64_t)s->tx_window - credit))
					break;
				if (credit < 0 && s->tx_credit < INT32_MIN - credit)
					s->tx_credit = INT32_MIN;
				else
					s->tx_credit += credit;
				if (s->tx_credit > (int64_t)s->tx_window)
					s->tx_credit = s->tx_window;
			}
			break;
		}
		if (length || !s->waiting_ack)
			break;
		next = s->next_write;
		next_length = s->next_length;
		checksum = s->next_checksum;
		s->next_write = NULL;
		s->waiting_ack = next != NULL;
		break;
	case ADB_COMMAND_CLSE:
		drain = !s->opening && adb_session_drains(s);
		s->opening = false;
		s->waiting_ack = false;
		cancelled = s->next_write;
		s->next_write = NULL;
		if (s->close_sent) {
			s->stopped = true;
			defer_close_reply = true;
		} else if (drain) {
			s->close_requested = true;
			defer_close_reply = true;
		} else {
			s->stopped = true;
		}
		break;
	case ADB_COMMAND_WRTE:
		if (s->close_requested || s->input_closed || s->finished) {
			/* A late tail may still be drained; drop it if one is active. */
			if (s->finished || s->input_closed ||
			    (s->delayed_ack ? s->rx_used != 0 : s->received != 0)) {
				s->state->late_writes_dropped++;
				s->late_writes_dropped++;
			} else if (s->delayed_ack) {
				r = adb_receive_queued(s, payload, length, &flags);
			} else if (length) {
				uint8_t *previous = s->input;

				s->input = input;
				input = previous;
				s->received = length;
				s->consumed = 0;
			}
			break;
		}
		if (s->delayed_ack) {
			r = adb_receive_queued(s, payload, length, &flags);
			break;
		}
		if (s->received) {
			r = adb_receive_queued(s, payload, length, &flags);
			/* The service may have used up its input in the meantime. */
			cancelled = adb_next_input_locked(s);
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
	if ((r == EOVERFLOW || r == ENOMEM) && command == ADB_COMMAND_WRTE) {
		s->stopped = true;
		s->close_requested = true;
		s->input_closed = true;
		close_delayed = true;
		dropped = r;
		held = s->rx_used + s->rx_credit_pending;
		window = s->rx_window;
		r = 0;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(cancelled);
	free(input);
	if (dropped)
		log_warn("ADB stream %u closed: cannot take %zu bytes on top of %zu, window %u: %s",
			 local, length, held, window, strerror(dropped));
	if (close_delayed) {
		wait_queue_wake_all(&state->changed);
		(void)adb_queue_message(state, ADB_COMMAND_CLSE, local, remote,
					 NULL, 0);
		return 0;
	}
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
		return adb_send_ready(s, 0);
	return r;
}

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
#ifndef CONFIG_AUXINSTALL_ENFORCING
	if (s->root)
		adb_root_session_ended();
#endif
	return r;
}
