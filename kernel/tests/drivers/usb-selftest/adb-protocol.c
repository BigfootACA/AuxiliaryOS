// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include "../../../drivers/usb/gadget/adb/adb.h"
#include "usb-selftest-private.h"
#include "adb-auth-fixture.h"

static int adb_test_queue(usb_ep *ep, usb_request *request)
{
	(void)ep;
	(void)request;
	return 0;
}

static const usb_ep_ops adb_test_ep_ops = { .queue = adb_test_queue };

struct adb_cancel_test {
	adb_session *session;
	completion entered;
};

static int adb_cancel_writer(void *argument)
{
	struct adb_cancel_test *test = argument;

	complete(&test->entered);
	return adb_stream_write(test->session, "blocked", 7);
}

static int adb_test_authorize(adb_state *state, uint64_t id, bool allow)
{
	ipcbus_kconn *conn = NULL;
	ipcbus_writer writer;
	uint64_t data[16], reply[16];
	const void *value;
	size_t length, used;
	int status = 0, r;

	ipcbus_writer_init(&writer, data, sizeof(data));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id");
	ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "allow");
	ipcbus_write_bool(&writer, allow);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &value, &length);
	if (!r)
		r = ipcbus_kconn_create(0, &conn);
	if (!r)
		r = ipcbus_kconn_call(conn, state->auth_path, "Authorize", value,
				     length, reply, sizeof(reply), &used, &status,
				     1000);
	if (conn)
		ipcbus_kconn_destroy(conn);
	ipcbus_writer_fini(&writer);
	return r ? r : -status;
}

static void adb_test_portal(adb_state *state)
{
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char key[701];
	unsigned int bits = 0;
	uint32_t accumulator = 0;
	size_t at = 0;
	uint64_t id;

	for (size_t i = 0; i < sizeof(adb_test_key); i++) {
		accumulator = accumulator << 8 | adb_test_key[i];
		bits += 8;
		while (bits >= 6) {
			bits -= 6;
			key[at++] = alphabet[(accumulator >> bits) & 63];
		}
	}
	if (bits)
		key[at++] = alphabet[(accumulator << (6 - bits)) & 63];
	key[at++] = '=';
	key[at] = 0;
	completion_init(&state->rx_ready, "adb-auth-test");
	check(!adb_auth_init(state), "publish ADB authorization methods");
	state->connected = false;
	check(adb_auth_offer(state, key, sizeof(key)) == EACCES,
	      "a public key alone cannot reuse remembered host trust");
	memcpy(state->token, adb_test_token, sizeof(state->token));
	state->token_valid = true;
	state->challenge_pending = true;
	state->tx_count = 0;
	state->tx_active = false;
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_AUTH),
		.arg0 = usb_cpu_to_le32(2),
	};
	check(!adb_protocol_receive(state, &message, adb_test_signature,
				    sizeof(adb_test_signature)) &&
		      state->auth_signature_count == 1,
	      "remember a host signature while its key is unknown");
	message.arg0 = usb_cpu_to_le32(3);
	check(!adb_protocol_receive(state, &message, key, sizeof(key)) && state->auth_id &&
		      !state->connected && !adb_auth_take(state),
	      "unknown ADB key stays unauthorized without a user answer");
	id = state->auth_id;
	check(!adb_test_authorize(state, id, false) && !state->auth_id &&
		      !adb_auth_take(state) && !state->connected,
	      "portal denial leaves an unknown host unauthorized");
	check(adb_test_authorize(state, id, true) == ESTALE,
	      "reject stale authorization after denial");
	(void)adb_auth_offer(state, key, sizeof(key));
	check(!state->auth_id, "do not repeat a denied question on one connection");
	adb_auth_reset(state);
	state->auth_signature_count = 1;
	(void)adb_auth_offer(state, key, sizeof(key));
	state->auth_deadline = 0;
	check(adb_test_authorize(state, state->auth_id, true) == ESTALE &&
		      !adb_auth_take(state),
	      "the kernel rejects an expired approval even when the portal is stalled");
	adb_auth_reset(state);
	state->auth_signature_count = 1;
	check(!adb_auth_offer(state, key, sizeof(key)) &&
		      !adb_test_authorize(state, state->auth_id, true) &&
		      !state->connected && adb_auth_take(state) &&
		      !adb_auth_take(state),
	      "portal acceptance is consumed once by the USB worker");
	adb_auth_reset(state);
	state->auth_signature_count = 1;
	(void)adb_auth_offer(state, key, sizeof(key));
	id = state->auth_id;
	state->configured = false;
	adb_auth_cancel(state);
	check(!state->auth_id && state->auth_signature_count == 1 &&
		      adb_auth_offer(state, key, sizeof(key)) == ESHUTDOWN,
	      "transport cancellation revokes the request without racing receive signature state");
	check(adb_test_authorize(state, id, true) == ESTALE,
	      "disconnect invalidates an outstanding host authorization");
	adb_auth_reset(state);
	state->configured = true;
	state->connected = true;
	check(!adb_protocol_receive(state, &message, key, sizeof(key)) &&
		      state->connected,
	      "late host authentication does not tear down an accepted connection");
	adb_auth_destroy(state);
}

void test_usb_adb_protocol(void)
{
	usb_request request = { .allocated = true };
	usb_ep endpoint = { .name = "adb-test-in",
			    .ops = &adb_test_ep_ops,
			    .address = 0x81,
			    .enabled = true };
	usb_function function = { 0 };
	adb_state *state = zalloc(sizeof(*state));
	adb_message message = { .command = usb_cpu_to_le32(ADB_COMMAND_OPEN),
				.arg0 = usb_cpu_to_le32(7) };
	adb_session *s;
	uint8_t output[8], signature[256];
	size_t used;
	unsigned int count;
	bool invalid_rejected = true;

	if (!state) {
		check(false, "allocate ADB protocol test state");
		return;
	}
	request.ep = &endpoint;
	function.endpoints[1] = &endpoint;
	state->function = &function;
	state->in_request = &request;
	state->configured = true;
	state->changed = (wait_queue)wait_queue_initiator("adbd-test");
	spinlock_init(&state->tx_lock);
	check(!adb_auth_challenge(state) && state->challenge_pending &&
		      state->token_valid && state->tx_count == 1 &&
		      usb_get_le32(&state->tx_frames[0].message.command) ==
			      ADB_COMMAND_AUTH,
	      "generate an ADB auth token immediately without hardware entropy");
	state->tx_count = 0;
	state->tx_active = false;
	state->tx_stage = ADB_TX_HEADER;
	state->challenge_pending = false;
	state->token_valid = false;
	request.queued = false;
	check(adb_protocol_receive(state, &message, "shell:id", 9) == EACCES &&
		      !state->tx_count,
	      "reject ADB services before connection authorization");
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_CNXN),
		.arg0 = usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
		.arg1 = usb_cpu_to_le32(1024),
	};
	state->no_auth = true;
	check(!adb_protocol_receive(state, &message, NULL, 0) &&
		      state->connected && state->peer_payload == 1024 &&
		      state->tx_count == 1,
	      "negotiate an explicitly unauthenticated debugging connection and peer payload limit");
	check(usb_get_le32(&state->tx_frames[0].message.command) ==
			      ADB_COMMAND_CNXN &&
		      memmem(state->tx_frames[0].payload,
			     state->tx_frames[0].payload_length, "shell_v2", 8),
	      "advertise the implemented ADB shell protocol");
	s = &state->sessions[0];
	s->state = state;
	s->active = true;
	s->stopped = false;
	s->local_id = 3;
	s->remote_id = 7;
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(3),
	};
	count = state->tx_count;
	check(!adb_protocol_receive(state, &message, "abcdef", 6) &&
		      s->received == 6 && state->tx_count == count,
	      "defer ADB input acknowledgement until the service consumes it");
	check(adb_protocol_receive(state, &message, "x", 1) == EPROTO &&
		      s->received == 6,
	      "reject a second unacknowledged ADB write without overwriting service input");
	check(!adb_stream_read(s, output, 2, &used, false) && used == 2 &&
		      !memcmp(output, "ab", 2) && state->tx_count == count,
	      "partially consume ADB input while preserving transport backpressure");
	check(!adb_stream_read(s, output, sizeof(output), &used, false) &&
		      used == 4 && !memcmp(output, "cdef", 4) && !s->received &&
		      state->tx_count == count + 1 &&
		      usb_get_le32(&state->tx_frames[count].message.command) ==
			      ADB_COMMAND_OKAY,
	      "acknowledge exactly the completed ADB input frame");
	check(adb_stream_read(s, output, sizeof(output), &used, false) ==
		      EAGAIN,
	      "report an empty nonblocking ADB service stream");
	s->waiting_ack = true;
	message.command = usb_cpu_to_le32(ADB_COMMAND_OKAY);
	check(!adb_protocol_receive(state, &message, NULL, 0) &&
		      !s->waiting_ack,
	      "release an ADB output producer on its matching host acknowledgement");
	message.command = usb_cpu_to_le32(ADB_COMMAND_CLSE);
	check(!adb_protocol_receive(state, &message, NULL, 0) && s->stopped &&
		      adb_stream_read(s, output, sizeof(output), &used,
				      false) == ESHUTDOWN,
	      "cancel a service on host close and refuse subsequent stream reads");
	{
		struct adb_cancel_test test = { .session = s };
		task *writer;
		int code = 0;

		s->stopped = false;
		state->tx_count = ADB_TX_QUEUE_DEPTH;
		completion_init(&test.entered, "adbd-cancel");
		writer = task_create_kernel_ex("adbd-cancel-test",
					       adb_cancel_writer, &test,
					       TASK_PRIORITY_DEFAULT, false);
		if (writer && !task_start(writer)) {
			(void)wait_for_completion(&test.entered);
			bool blocked = false;

			for (unsigned int i = 0; i < 100 && !blocked; i++) {
				sched_lock_acquire();
				blocked = writer->waiting == &state->changed;
				sched_lock_release();
				if (!blocked)
					task_msleep(1);
			}
			check(blocked,
			      "observe the ADB producer waiting for transmit queue space");
			uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);

			s->stopped = true;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			wait_queue_wake_all(&state->changed);
			check(!task_join(writer, &code) && code == ESHUTDOWN,
			      "cancel a real ADB worker blocked behind a full transmit queue");
		} else {
			if (writer)
				task_free(writer);
			check(false, "start the ADB queue cancellation worker");
		}
	}
	adb_protocol_reset(state);
	check(!state->connected && s->active && s->stopped &&
		      !state->challenge_pending,
	      "reset ADB authorization while retaining stopped worker ownership");
	check(adb_rsa_verify(adb_test_key, adb_test_signature, adb_test_token),
	      "verify an independently generated Android RSA-2048 host signature");
	for (size_t i = 0; i < sizeof(signature); i++) {
		memcpy(signature, adb_test_signature, sizeof(signature));
		signature[i] ^= 1;
		invalid_rejected &= !adb_rsa_verify(adb_test_key, signature,
						    adb_test_token);
	}
	check(invalid_rejected,
	      "reject every single-byte mutation of an Android host signature");
	memcpy(signature, adb_test_token, sizeof(adb_test_token));
	signature[0] ^= 1;
	check(!adb_rsa_verify(adb_test_key, adb_test_signature, signature),
	      "bind Android host authorization to the current random challenge");
	adb_test_portal(state);
	free(state);
}
