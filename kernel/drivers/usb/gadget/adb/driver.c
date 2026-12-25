/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-adb"
#include <defines.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <kernel/core/log.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/kernel.h>
#include <kernel/core/spinlock.h>
#include <kernel/mm/memory.h>
#include <kernel/usb/usb-composite.h>
#include <kernel/time/timer.h>
#include <kernel/task/handoff.h>
#include <kernel/tty/serial.h>
#include <kernel/core/initdata.h>
#include <kernel/ipc/ipcbus.h>
#include "adb.h"

static int adb_counter_namespace_prepare(void){
	return 0;
}

REGISTER_IPCBUS_NAMESPACE(usb_adb_counters,
	"/kernel/usb/gadget/adb", adb_counter_namespace_prepare);

static void adb_trace(adb_state*state,const char*why,int status,size_t actual){
	char line[256];
	int length;
	if (!state || !state->function || !state->function->gadget)
		return;
	length = snprintf(
		line,sizeof(line),
		"adb-state %s cfg=%u spd=%u out=%#x/%u in=%#x/%u pend=%u tx=%u/%u "
		"rx=%zu/%zu st=%d act=%zu out#=%llu lat=%llu/%llu",
		why,state->configured?1U:0U,(unsigned)state->function->gadget->speed,
		state->out_descriptor.bEndpointAddress,
		(unsigned)usb_get_le16(&state->out_descriptor.wMaxPacketSize),
		state->in_descriptor.bEndpointAddress,
		(unsigned)usb_get_le16(&state->in_descriptor.wMaxPacketSize),
		state->out_pending?1U:0U,state->tx_active?1U:0U,state->tx_count,
		state->rx_received,state->rx_expected,status,actual,
		(unsigned long long)state->out_completion_count,
		(unsigned long long)state->out_request_latency_ms,
		(unsigned long long)state->out_max_request_latency_ms
	);
	if(length<=0)return;
	log_debug("%s", line);
	if(length<(int)sizeof(line)-1){
		line[length++]='\n';
		line[length]=0;
	}
	(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
}

static int adb_counters_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	adb_state*state=priv;
	(void)read;
	if(!state||!w)return EINVAL;
	(void)ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"out_completions");
	(void)ipcbus_write_int(w,state->out_completion_count);
	ipcbus_write_key(w,"rx_completions");
	(void)ipcbus_write_int(w,state->rx_completion_count);
	ipcbus_write_key(w,"out_request_latency_ms");
	(void)ipcbus_write_int(w,state->out_request_latency_ms);
	ipcbus_write_key(w,"out_max_request_latency_ms");
	(void)ipcbus_write_int(w,state->out_max_request_latency_ms);
	ipcbus_write_key(w,"rx_request_latency_ms");
	(void)ipcbus_write_int(w,state->rx_request_latency_ms);
	ipcbus_write_key(w,"rx_max_request_latency_ms");
	(void)ipcbus_write_int(w,state->rx_max_request_latency_ms);
	ipcbus_write_key(w,"wake_latency_ms");
	(void)ipcbus_write_int(w,state->wake_latency_ms);
	ipcbus_write_key(w,"wake_max_latency_ms");
	(void)ipcbus_write_int(w,state->wake_max_latency_ms);
	ipcbus_write_key(w,"late_writes_dropped");
	(void)ipcbus_write_int(w,state->late_writes_dropped);
	(void)ipcbus_write_map_end(w);
	return 0;
}

int adb_counters_publish(adb_state*state){
	int r;
	if(!state||state->counters_property)return 0;
	state->counters_property=NULL;
	r=ipcbus_kproperty_create_lazy("/kernel/usb/gadget/adb","Counters",
		IPCBUS_PROP_READONLY,0444,NULL,adb_counters_read,state,
		&state->counters_property);
	if(r){
		state->counters_property=NULL;
		log_warn("ADB counter property unavailable: %s",strerror(r));
	}
	return r;
}

void adb_counters_destroy(adb_state*state){
	if(!state)return;
	ipcbus_kproperty_destroy(state->counters_property);
	state->counters_property=NULL;
}

static uint32_t adb_checksum(const void *payload, size_t length)
{
	const uint8_t *bytes = payload;
	uint32_t checksum = 0;
	for (size_t index = 0; index < length; index++)
		checksum += bytes[index];
	return checksum;
}

static adb_tx_frame *adb_current_tx_locked(adb_state *state)
{
	if (!state || !state->tx_count)
		return NULL;
	return &state->tx_frames[state->tx_head];
}

static void adb_prepare_tx_locked(adb_state *state)
{
	adb_tx_frame *frame = adb_current_tx_locked(state);
	usb_request *request = state->in_request;
	if (state->tx_stage == ADB_TX_HEADER) {
		request->buf = &frame->message;
		request->length = sizeof(frame->message);
	} else {
		request->buf = frame->payload;
		request->length = frame->payload_length;
	}
	request->zero = false;
	request->short_not_ok = false;
}

static bool adb_start_next_tx_locked(adb_state *state)
{
	if (state->tx_active || !state->configured || !state->tx_count)
		return false;
	state->tx_active = true;
	if (state->tx_notify)
		return true;
	state->tx_stage = ADB_TX_HEADER;
	adb_prepare_tx_locked(state);
	return true;
}

static bool adb_finish_tx_stage_locked(adb_state *state)
{
	adb_tx_frame *frame = adb_current_tx_locked(state);
	if (state->tx_stage == ADB_TX_HEADER && frame &&
	    frame->payload_length) {
		state->tx_stage = ADB_TX_PAYLOAD;
		adb_prepare_tx_locked(state);
		return true;
	}
	if (state->tx_count) {
		state->tx_head = (state->tx_head + 1U) % ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
	}
	state->tx_active = false;
	return adb_start_next_tx_locked(state);
}

static void adb_queue_prepared_tx(adb_state *state)
{
	if (state->tx_notify) {
		state->tx_notify(state);
		return;
	}
	if (state->in_traced < 8U)
		adb_trace(state, "in-queue", 0, state->in_request->length);
	int r = usb_ep_queue(state->function->endpoints[1], state->in_request);
	uintn_t flags;

	if (!r)
		return;
	log_warn("ADB transmit queue failed: %s (queued %u allocated %u)",
		 strerror(r), state->in_request->queued,
		 state->in_request->allocated);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	state->transport_error = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	wait_queue_wake_all(&state->changed);
	complete(&state->rx_ready);
}

static bool adb_write_cancelled(adb_state *state, uint32_t command,
				uint32_t local, uint32_t remote)
{
	if (command != ADB_COMMAND_WRTE && command != ADB_COMMAND_OPEN)
		return false;
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &state->sessions[i];

		/* The second argument of OPEN is a window, not the peer's stream. */
		if (s->active && s->local_id == local &&
		    (command == ADB_COMMAND_OPEN || s->remote_id == remote))
			return adb_session_stopped_locked(s) || s->close_requested;
	}
	return true;
}

void adb_tx_buffers_free(adb_state *state)
{
	for (unsigned int i = 0; i < ADB_TX_QUEUE_DEPTH; i++) {
		adb_tx_frame *frame = &state->tx_frames[i];
		if (frame->payload != frame->small)
			free(frame->payload);
		frame->payload = NULL;
	}
}

int adb_send_prepared(adb_state *state, uint32_t command, uint32_t arg0,
		      uint32_t arg1, const void *payload, size_t payload_length,
		      uint8_t *copy, uint32_t checksum)
{
	adb_tx_frame *frame;
	unsigned index;
	bool start;
	uintn_t flags;
	uint8_t *retired;
	uint64_t waited = 0, deadline;

	deadline = timer_read_milliseconds() + ADB_IO_TIMEOUT_MS;
	if (deadline < ADB_IO_TIMEOUT_MS)
		deadline = UINT64_MAX;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	while (state->tx_count >= ADB_TX_QUEUE_DEPTH && state->configured &&
	       !state->transport_error &&
	       !adb_write_cancelled(state, command, arg0, arg1)) {
		int r;

		if (!waited)
			waited = timer_read_milliseconds();
		uint64_t now = timer_read_milliseconds();

		if (now >= deadline) {
			r = ETIMEDOUT;
		} else {
			r = sched_handoff_wait(&state->changed, &state->tx_lock,
				       &flags, deadline - now);
		}
		if (r) {
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			free(copy);
			return r;
		}
	}
	if (waited && timer_read_milliseconds() - waited >= ADB_STALL_MS)
		log_warn("ADB command %#x waited %llu ms for transmit space (active %d)",
			 command,
			 (unsigned long long)(timer_read_milliseconds() - waited),
			 state->tx_active);
	if (!state->configured || state->transport_error ||
	    adb_write_cancelled(state, command, arg0, arg1)) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		free(copy);
		return ESHUTDOWN;
	}
	index = (state->tx_head + state->tx_count) % ADB_TX_QUEUE_DEPTH;
	frame = &state->tx_frames[index];
	retired = frame->payload == frame->small ? NULL : frame->payload;
	frame->payload = copy ? copy : frame->small;
	frame->message = (adb_message){
		.command = usb_cpu_to_le32(command),
		.arg0 = usb_cpu_to_le32(arg0),
		.arg1 = usb_cpu_to_le32(arg1),
		.data_length = usb_cpu_to_le32((uint32_t)payload_length),
		.data_checksum = usb_cpu_to_le32(checksum),
		.magic = usb_cpu_to_le32(command ^ UINT32_MAX),
	};
	frame->payload_length = payload_length;
	if (!copy && payload_length)
		memcpy(frame->payload, payload, payload_length);
	state->tx_count++;
	start = adb_start_next_tx_locked(state);
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	free(retired);
	if (start)
		adb_queue_prepared_tx(state);
	return 0;
}

int adb_queue_message(adb_state *state, uint32_t command, uint32_t local,
		      uint32_t remote, const void *data, size_t length)
{
	uint8_t *copy = NULL;

	if (!state || length > ADB_MAX_PAYLOAD || (!data && length))
		return EINVAL;
	uint32_t checksum = state->peer_version >= ADB_PROTOCOL_VERSION ? 0 :
			    adb_checksum(data, length);
	if (length > sizeof(state->tx_frames[0].small)) {
		copy = malloc(length);
		if (!copy)
			return ENOMEM;
		memcpy(copy, data, length);
	}
	return adb_send_prepared(state, command, local, remote, data, length, copy, checksum);
}

int adb_submit_wrte(adb_session *s, const void *data, size_t length)
{
	adb_state *state = s->state;
	uint8_t *copy = malloc(length);
	if (!copy)
		return ENOMEM;
	memcpy(copy, data, length);
	uint32_t checksum = state->peer_version >= ADB_PROTOCOL_VERSION ? 0 :
			    adb_checksum(copy, length);
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	int r = 0;
	uint64_t start = timer_read_milliseconds();

	while ((s->next_write || (s->delayed_ack && s->tx_credit <= 0)) &&
	       !adb_session_stopped_locked(s) &&
	       !s->close_requested && !r) {
		uint64_t elapsed = timer_read_milliseconds() - start;

		r = elapsed >= ADB_IO_TIMEOUT_MS ? ETIMEDOUT :
			sched_handoff_wait(&state->changed, &state->tx_lock, &flags,
					   ADB_IO_TIMEOUT_MS - elapsed);
	}
	if (r || adb_session_stopped_locked(s) || s->close_requested) {
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		free(copy);
		return r ? r : ESHUTDOWN;
	}
	if (s->delayed_ack) {
		s->tx_credit -= (int64_t)length;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return adb_send_prepared(state, ADB_COMMAND_WRTE, s->local_id,
					 s->remote_id, copy, length, copy, checksum);
	}
	if (s->waiting_ack) {
		s->next_write = copy;
		s->next_length = length;
		s->next_checksum = checksum;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return 0;
	}
	s->waiting_ack = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	r = adb_send_prepared(state, ADB_COMMAND_WRTE, s->local_id, s->remote_id,
			      copy, length, copy, checksum);
	if (r) {
		flags = spinlock_lock_irqsave(&state->tx_lock);
		s->waiting_ack = false;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
	}
	return r;
}

static void adb_in_complete(usb_ep *ep, usb_request *request)
{
	adb_state *state = request ? request->context : NULL;
	bool queue = false;
	uintn_t flags;
	(void)ep;
	if (!state)
		return;
	if (state->in_traced < 8U || request->status) {
		state->in_traced++;
		adb_trace(state, "in", request->status, request->actual);
	}
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (request->status || request->actual != request->length) {
		state->transport_error = true;
		state->tx_active = false;
	} else
		queue = adb_finish_tx_stage_locked(state);
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (request->status && request->status != ESHUTDOWN &&
	    request->status != ECONNRESET)
		log_warn("ADB bulk IN transfer failed: %s",
			 strerror(request->status));
	wait_queue_wake_all(&state->changed);
	if (state->transport_error)
		complete(&state->rx_ready);
	if (queue)
		adb_queue_prepared_tx(state);
}

static int adb_queue_out(adb_state *state)
{
	int r;
	size_t length;

	if (!state->configured)
		return ESHUTDOWN;
	if (__atomic_load_n(&state->out_pending, __ATOMIC_ACQUIRE))
		return 0;
	if (state->rx_received >= ADB_RX_BUFFER_SIZE)
		return EOVERFLOW;
	state->out_request->buf = state->rx_buffer + state->rx_received;
	length = MIN(ADB_RX_CHUNK_SIZE,
		     ADB_RX_BUFFER_SIZE - state->rx_received);
	if (state->rx_expected > state->rx_received)
		length = MAX(length, state->rx_expected - state->rx_received);
	size_t tail = length == ADB_MAX_PAYLOAD ? ADB_MAX_PAYLOAD / 2 : 0;
	state->out_split = tail != 0;
	state->out_request->length = length - tail;
	state->out_request->zero = false;
	state->out_request->short_not_ok = false;
	__atomic_store_n(&state->out_inflight, tail ? 2 : 1, __ATOMIC_RELEASE);
	__atomic_store_n(&state->out_pending, true, __ATOMIC_RELEASE);
	r = usb_ep_queue(state->function->endpoints[0], state->out_request);
	if (r) {
		state->out_split = false;
		__atomic_store_n(&state->out_inflight, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&state->out_pending, false, __ATOMIC_RELEASE);
		return r;
	}
	if (tail) {
		state->out_tail->length = tail;
		r = usb_ep_queue(state->function->endpoints[0], state->out_tail);
		if (r) {
			/* The accepted prefix must retire before retrying its suffix. */
			state->out_split = false;
			if (!__atomic_sub_fetch(&state->out_inflight, 1, __ATOMIC_ACQ_REL)) {
				__atomic_store_n(&state->out_pending, false, __ATOMIC_RELEASE);
				complete(&state->rx_ready);
			}
		}
	}
	return 0;
}

static void adb_out_complete(usb_ep *ep, usb_request *request)
{
	adb_state *state = request->context;
	uint64_t completed = timer_read_milliseconds();
	uint64_t latency;

	(void)ep;
	state->out_completed_ms = completed;
	state->out_queued_ms = request->queued_at;
	state->out_completion_count++;
	latency = adb_request_latency_ms(request->queued_at, completed);
	state->out_request_latency_ms = latency;
	if (latency > state->out_max_request_latency_ms)
		state->out_max_request_latency_ms = latency;
	if (state->out_traced < 12U || request->status) {
		state->out_traced++;
		adb_trace(state, "out", request->status, request->actual);
	}
	if (!__atomic_sub_fetch(&state->out_inflight, 1, __ATOMIC_ACQ_REL)) {
		__atomic_store_n(&state->out_pending, false, __ATOMIC_RELEASE);
		complete(&state->rx_ready);
	}
}

static void adb_rx_drop(adb_state *state, size_t length)
{
	if (length >= state->rx_received) {
		state->rx_received = 0;
		return;
	}
	memmove(state->rx_buffer, state->rx_buffer + length,
		state->rx_received - length);
	state->rx_received -= length;
}

/*
 * Drops the host connection but keeps receiving. The host recovers by sending
 * CNXN, the only header accepted until then; an exiting daemon would leave a
 * configured device that never reads again, which the host reports offline.
 */
static void adb_connection_reset(adb_state *state, const char *reason)
{
	uintn_t flags;

	if (!state->resync)
		log_warn("ADB connection reset: %s", reason);
	adb_protocol_reset(state);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (!state->tx_active) {
		state->tx_head = 0;
		state->tx_count = 0;
		state->tx_stage = ADB_TX_HEADER;
	}
	state->transport_error = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	wait_queue_wake_all(&state->changed);
	state->rx_received = state->rx_expected = 0;
	state->resync = true;
}

/* Validates a complete header; returns false when it must be dropped. */
static bool adb_accept_header(adb_state *state)
{
	uint32_t command, length;

	memcpy(&state->rx_message, state->rx_buffer, sizeof(adb_message));
	command = usb_get_le32(&state->rx_message.command);
	length = usb_get_le32(&state->rx_message.data_length);
	if (usb_get_le32(&state->rx_message.magic) != (command ^ UINT32_MAX) ||
	    length > ADB_MAX_PAYLOAD) {
		if (!state->resync)
			log_warn("ADB malformed header: command %#x length %u",
				 command, length);
		adb_connection_reset(state, "malformed header");
		return false;
	}
	if (state->resync && command != ADB_COMMAND_CNXN) {
		adb_rx_drop(state, sizeof(adb_message));
		return false;
	}
	state->rx_expected = sizeof(adb_message) + length;
	return true;
}

static void adb_handle_message(adb_state *state)
{
	size_t consumed = state->rx_expected;
	size_t length = consumed - sizeof(adb_message);
	uint32_t command = usb_get_le32(&state->rx_message.command);
	uint32_t version = command == ADB_COMMAND_CNXN ?
				   usb_get_le32(&state->rx_message.arg0) :
				   state->peer_version;
	uint64_t start;
	int r;

	if (version < ADB_PROTOCOL_VERSION &&
	    usb_get_le32(&state->rx_message.data_checksum) !=
		    adb_checksum(state->rx_buffer + sizeof(adb_message), length)) {
		adb_connection_reset(state, "payload checksum mismatch");
		return;
	}
	if (command == ADB_COMMAND_CNXN)
		state->resync = false;
	start = timer_read_milliseconds();
	r = adb_protocol_receive(state, &state->rx_message,
				 state->rx_buffer + sizeof(adb_message), length);
	if (timer_read_milliseconds() - start >= ADB_STALL_MS)
		log_warn("ADB command %#x took %llu ms", command,
			 (unsigned long long)(timer_read_milliseconds() - start));
	if (state->rx_received >= consumed) {
		adb_rx_drop(state, consumed);
		state->rx_expected = 0;
	}
	if (r == EAGAIN && command == ADB_COMMAND_CNXN) {
		/* No entropy source yet: keep the host waiting for AUTH. */
		if (!state->resync)
			log_warn("ADB authentication unavailable: %s", strerror(r));
		state->resync = true;
		return;
	}
	if (r && r != EACCES && r != ENOTSUP) {
		log_warn("ADB command %#x failed: %s", command, strerror(r));
		adb_connection_reset(state, "command failed");
	}
}

static void adb_process_rx(adb_state *state)
{
	while (state->configured && state->rx_received) {
		if (!state->rx_expected) {
			if (state->rx_received < sizeof(adb_message))
				break;
			if (!adb_accept_header(state))
				continue;
		}
		if (state->rx_received < state->rx_expected)
			break;
		adb_handle_message(state);
	}
}

static int adb_rearm_out(adb_state *state)
{
	usb_ep *ep = state->function->endpoints[0];
	enum { RX_SUBMIT, RX_RESTORE, RX_FAILED } phase = RX_SUBMIT;
	unsigned int recoveries = 0;
	uintn_t flags;
	int r;

	if ((r = mutex_lock(&state->rx_lock)))
		return r;
	r = state->rx_error;
	if (r)
		goto out;
	while (phase != RX_FAILED) {
		if (!state->configured) {
			r = ESHUTDOWN;
			break;
		}
		switch (phase) {
		case RX_SUBMIT:
			r = adb_queue_out(state);
			if (!r)
				goto out;
			if (!recoveries)
				log_warn("ADB receive queue failed: %s", strerror(r));
			phase = recoveries < ADB_RX_RECOVERY_LIMIT ? RX_RESTORE : RX_FAILED;
			break;
		case RX_RESTORE:
			/* Rejection has no callback; a checked reset permits a new submission. */
			r = usb_ep_disable(ep);
			if (!r && state->configured)
				r = usb_ep_enable(ep, &state->out_descriptor, NULL);
			recoveries++;
			phase = r ? RX_FAILED : RX_SUBMIT;
			break;
		case RX_FAILED:
			break;
		}
	}
	flags = spinlock_lock_irqsave(&state->tx_lock);
	state->transport_error = true;
	__atomic_store_n(&state->rx_error, r, __ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	log_warn("ADB receive stopped after %u recoveries: %s", recoveries, strerror(r));
	wait_queue_wake_all(&state->changed);
	complete(&state->rx_ready);
out:
	mutex_unlock(&state->rx_lock);
	return r;
}

static int adb_daemon(void *argument)
{
	adb_state *state = argument;
	int r = 0;

	while (state->configured) {
		r = wait_for_completion_handoff(&state->rx_ready);
		if (r)
			break;
		if (!state->configured)
			break;
		r = __atomic_load_n(&state->rx_error, __ATOMIC_ACQUIRE);
		if (r)
			break;
		if (state->out_completed_ms) {
			uint64_t latency=timer_read_milliseconds()-
				state->out_completed_ms;
			state->wake_latency_ms=latency;
			if(latency>state->wake_max_latency_ms)
				state->wake_max_latency_ms=latency;
			if (latency>=ADB_STALL_MS)
				log_warn("ADB receiver woke %llu ms after its transfer",
					 (unsigned long long)latency);
		}
		state->out_completed_ms = 0;
		if (state->transport_error)
			adb_connection_reset(state, "transmit failed");
		bool pending = __atomic_load_n(&state->out_pending, __ATOMIC_ACQUIRE);
		if (!pending && state->out_split) {
			usb_request *first = state->out_request, *tail = state->out_tail;
			state->out_split = false;
			if (!first->status && tail->status)
				first->status = tail->status;
			if (first->actual > first->length || tail->actual > tail->length)
				first->status = EOVERFLOW;
			if (!first->status) {
				memcpy((uint8_t *)first->buf + first->actual, tail->buf, tail->actual);
				first->actual += tail->actual;
			}
		}
		if (!pending && state->out_request->status) {
			if (!state->configured)
				break;
			/* EPIPE: the host cleared the halt, as it does when it opens the device. */
			if (state->out_request->status == EPIPE) {
				log_debug("ADB host cleared the OUT endpoint halt");
				state->resync = true;
			} else {
				log_warn("ADB receive failed: %s",
					 strerror(state->out_request->status));
			}
			state->out_request->status = 0;
			adb_connection_reset(state, "receive failed");
		} else if (!pending &&
			   state->out_request->actual) {
			size_t actual = state->out_request->actual;

			state->out_request->actual = 0;
			if (actual > ADB_RX_BUFFER_SIZE - state->rx_received) {
				adb_connection_reset(state, "receive overflow");
			} else {
				state->rx_received += actual;
				state->rx_completion_count++;
				uint64_t latency = adb_request_latency_ms(
					state->out_queued_ms,
					timer_read_milliseconds());
				state->rx_request_latency_ms = latency;
				if (latency > state->rx_max_request_latency_ms)
					state->rx_max_request_latency_ms = latency;
				adb_process_rx(state);
			}
		}
		if (adb_auth_take(state)) {
			state->challenge_pending = false;
			(void)adb_protocol_authorized(state);
		}
		/* An OUT completion after this wake still belongs to the next iteration. */
		if (!pending && (r = adb_rearm_out(state)))
			break;
	}
	adb_protocol_reset(state);
	return r;
}

static void adb_prepare_endpoints(adb_state *state, usb_speed speed)
{
	uint16_t packet = speed >= USB_SPEED_SUPER ? 1024U :
			  speed == USB_SPEED_HIGH  ? 512U :
						     64U;
	state->out_descriptor = (usb_endpoint_descriptor){
		.bLength = sizeof(state->out_descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = state->function->endpoints[0]->address,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = usb_cpu_to_le16(packet),
		.bInterval = 0,
	};
	state->in_descriptor = state->out_descriptor;
	state->in_descriptor.bEndpointAddress =
		state->function->endpoints[1]->address;
}

static int adb_disable(adb_state *state)
{
	uintn_t flags;
	int first = 0, r;
	if (unlikely(!state))
		return EINVAL;
	flags = spinlock_lock_irqsave(&state->tx_lock);
	state->configured = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	(void)adb_reverse_reset(state);
	if ((r = mutex_lock(&state->rx_lock)))
		return r;
	r = usb_ep_disable(state->function->endpoints[1]);
	if (r)
		first = r;
	r = usb_ep_disable(state->function->endpoints[0]);
	if (r && !first)
		first = r;
	mutex_unlock(&state->rx_lock);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (!first) {
		state->tx_head = 0;
		state->tx_count = 0;
		state->tx_active = false;
		state->tx_stage = ADB_TX_HEADER;
	}
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	wait_queue_wake_all(&state->changed);
	complete(&state->rx_ready);
	if (state->daemon) {
		(void)task_join(state->daemon, NULL);
		state->daemon = NULL;
	}
	/* Workers use this state; wait for all of them before it is reused. */
	adb_sessions_stop(state);
	if (__atomic_load_n(&state->worker_timeout, __ATOMIC_ACQUIRE) && !first)
		first = EBUSY;
	state->rx_received = state->rx_expected = 0;
	state->transport_error = false;
	return first;
}

static int adb_set_configuration(usb_function *function, uint8_t configuration)
{
	adb_state *state = function ? function->private : NULL;
	int r;
	if (unlikely(!state || configuration > 1U))
		return EINVAL;
	r = adb_disable(state);
	if (!configuration) {
		adb_trace(state, "deconfig", r, 0);
		return r;
	}
	if (r)
		return r;
	adb_prepare_endpoints(state, function->gadget->speed);
	r = usb_ep_enable(function->endpoints[0], &state->out_descriptor, NULL);
	if (r) {
		adb_trace(state, "config-fail", r, 0);
		return r;
	}
	r = usb_ep_enable(function->endpoints[1], &state->in_descriptor, NULL);
	if (r) {
		(void)usb_ep_disable(function->endpoints[0]);
		adb_trace(state, "config-fail", r, 0);
		return r;
	}
	completion_reinit(&state->rx_ready);
	state->resync = false;
	state->out_pending = false;
	state->out_split = false;
	state->out_inflight = 0;
	state->out_traced = 0;
	state->in_traced = 0;
	state->out_completed_ms = 0;
	state->out_queued_ms = 0;
	state->out_completion_count = 0;
	state->out_request_latency_ms = 0;
	state->out_max_request_latency_ms = 0;
	state->rx_completion_count = 0;
	state->rx_request_latency_ms = 0;
	state->rx_max_request_latency_ms = 0;
	state->wake_latency_ms = 0;
	state->wake_max_latency_ms = 0;
	state->queue_error = false;
	state->rx_error = 0;
	state->configured = true;
	(void)adb_counters_publish(state);
	state->daemon = task_create_kernel_ex("adbd", adb_daemon, state,
					      TASK_PRIORITY_DEFAULT, false);
	if (!state->daemon) {
		r = ENOMEM;
		goto fail_start;
	}
	r = task_start(state->daemon);
	if (r) {
		task_free(state->daemon);
		state->daemon = NULL;
		goto fail_start;
	}
	r = adb_rearm_out(state);
	if (r) {
fail_start:
		adb_trace(state, "config-fail", r, 0);
		(void)adb_disable(state);
		return r;
	}
	adb_trace(state, "config", 0, 0);
	return 0;
}

static int adb_bind(usb_function *function)
{
	adb_state *state;
	int r = ENOMEM;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	char auth[16];
#endif
	if (unlikely(!function || function->endpoint_count != 2U))
		return EINVAL;
	state = zalloc(sizeof(*state));
	if (!state)
		return ENOMEM;
	state->function = function;
	state->next_local_id = 1;
	spinlock_init(&state->tx_lock);
	mutex_init(&state->rx_lock, "adbd-rx-control");
	adb_reverse_init(state);
	state->changed = (wait_queue)wait_queue_initiator("adbd");
	completion_init(&state->rx_ready, "adbd-rx");
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++)
		state->sessions[i].state = state;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	state->no_auth = cmdline_get_value(auth, sizeof(auth), "adb_auth") &&
			 !strcmp(auth, "off");
#endif
	function->private = state;
	/* RX cache invalidation must not cover CPU-owned protocol state. */
	state->rx_buffer = memalign(PAGE_SIZE, ADB_MAX_PAYLOAD + PAGE_SIZE);
	if (!state->rx_buffer)
		goto fail;
	state->out_request = usb_ep_alloc_request(function->endpoints[0]);
	if (!state->out_request)
		goto fail;
	state->out_tail = usb_ep_alloc_request(function->endpoints[0]);
	state->tail_buffer = memalign(PAGE_SIZE, ADB_MAX_PAYLOAD / 2);
	if (!state->out_tail || !state->tail_buffer)
		goto fail;
	state->out_tail->buf = state->tail_buffer;
	state->out_tail->complete = adb_out_complete;
	state->out_tail->context = state;
	state->in_request = usb_ep_alloc_request(function->endpoints[1]);
	if (!state->in_request)
		goto fail;
	state->out_request->complete = adb_out_complete;
	state->out_request->context = state;
	state->in_request->complete = adb_in_complete;
	state->in_request->context = state;
	r = adb_auth_init(state);
	if (r)
		goto fail;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	adb_state_register(state);
#endif
	return 0;
fail:
	adb_auth_destroy(state);
	r = errno ?: ENOMEM;
	if (state->in_request)
		usb_ep_free_request(function->endpoints[1], state->in_request);
	if (state->out_request)
		usb_ep_free_request(function->endpoints[0], state->out_request);
	if (state->out_tail)
		usb_ep_free_request(function->endpoints[0], state->out_tail);
	free(state->tail_buffer);
	function->private = NULL;
	free(state->rx_buffer);
	free(state);
	return r;
}

static void adb_unbind(usb_function *function)
{
	adb_state *state = function ? function->private : NULL;
	if (!state)
		return;
	if (adb_disable(state))
		return;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	adb_state_unregister(state);
#endif
	adb_auth_destroy(state);
	adb_counters_destroy(state);
	adb_tx_buffers_free(state);
	if (state->in_request)
		usb_ep_free_request(function->endpoints[1], state->in_request);
	if (state->out_request)
		usb_ep_free_request(function->endpoints[0], state->out_request);
	if (state->out_tail)
		usb_ep_free_request(function->endpoints[0], state->out_tail);
	free(state->tail_buffer);
	function->private = NULL;
	free(state->rx_buffer);
	free(state);
}

static const usb_function_endpoint adb_endpoints[] = {
	{ .direction = USB_DIR_OUT, .type = USB_ENDPOINT_XFER_BULK },
	{ .direction = USB_DIR_IN, .type = USB_ENDPOINT_XFER_BULK },
};

static const usb_os_descriptor adb_os_descriptor = {
	.compatible_id = "WINUSB",
	.interface_guid = "{F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}",
};

static const usb_function_driver adb_driver = {
	.name = "adb",
	.order = 50,
	.interface_count = 1,
	.endpoints = adb_endpoints,
	.endpoint_count = ARRAY_SIZE(adb_endpoints),
	.os = &adb_os_descriptor,
	.require_per_interface_class = true,
	.bind = adb_bind,
	.unbind = adb_unbind,
	.describe = adb_describe,
	.setup = NULL,
	.set_configuration = adb_set_configuration,
	.set_interface = NULL,
	.disconnect = NULL,
	.reset = NULL,
};

REGISTER_USB_FUNCTION(adb_function, &adb_driver);
