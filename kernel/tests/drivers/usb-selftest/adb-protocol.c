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
	check(!state->connected && !s->active && !state->challenge_pending,
	      "reset ADB authorization and session ownership on reconnect");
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
	free(state);
}
