// SPDX-License-Identifier: LGPL-3.0-or-later
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/tests/selftest.h>
#include<kernel/ns/capable.h>
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include <stdlib.h>
#include <string.h>
#include <kernel/task/task-api.h>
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

static void adb_test_shell_identity_transition(void)
{
	static const enum adb_shell_identity_failure failures[] = {
		ADB_SHELL_IDENTITY_FAIL_SETGROUPS,
		ADB_SHELL_IDENTITY_FAIL_SETGID,
		ADB_SHELL_IDENTITY_FAIL_SETUID,
		ADB_SHELL_IDENTITY_FAIL_CAPABILITIES,
		ADB_SHELL_IDENTITY_FAIL_NO_NEW_PRIVS,
	};

	for (size_t i = 0; i < ARRAY_SIZE(failures); i++) {
		task *t = task_new();
		bool unchanged = false;

		if (t) {
			uint64_t permitted = t->cap_permitted;
			uint64_t effective = t->cap_effective;
			uint64_t inheritable = t->cap_inheritable;
			uint64_t bounding = t->cap_bounding;
			uint64_t ambient = t->cap_ambient;

			unchanged = adb_set_shell_identity_with_failure(t, failures[i]) == EIO &&
				t->uid == 0 && t->euid == 0 && t->suid == 0 &&
				t->gid == 0 && t->egid == 0 && t->sgid == 0 &&
				t->ngroups == 0 && t->cap_permitted == permitted &&
				t->cap_effective == effective &&
				t->cap_inheritable == inheritable &&
				t->cap_bounding == bounding && t->cap_ambient == ambient &&
				!t->keep_caps && !t->securebits && !t->no_new_privs;
		}
		check(unchanged, "reject each injected shell credential step before publish");
		if (t)
			task_free(t);
	}

	task *t = task_new();

	check(t && !adb_set_shell_identity(t) && adb_shell_identity_valid(t),
	      "publish a complete shell credential transaction");
	if (!t)
		return;
	t->groups[0] = ADB_SHELL_GID;
	check(!adb_shell_identity_valid(t), "reject a residual supplementary group");
	t->groups[0] = 0;
	t->securebits = 1;
	check(!adb_shell_identity_valid(t), "reject residual securebits");
	t->securebits = 0;
	t->keep_caps = true;
	check(!adb_shell_identity_valid(t), "reject residual keep-caps state");
	t->keep_caps = false;
	t->no_new_privs = false;
	check(!adb_shell_identity_valid(t), "reject a missing no-new-privileges state");
	task_free(t);
}

struct adb_large_test {
	adb_state state;
	const uint8_t *data;
	size_t sent;
	unsigned int frames;
	bool valid;
	bool open_seen;
	uint32_t open_local;
	uint32_t last_command;
};

static void adb_large_notify(adb_state *state)
{
	struct adb_large_test *test = container_of(state, struct adb_large_test, state);
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	adb_tx_frame *frame = &state->tx_frames[state->tx_head];
	adb_message message = frame->message;
	bool write = usb_get_le32(&message.command) == ADB_COMMAND_WRTE;
	test->last_command = usb_get_le32(&message.command);
	if (!write && test->last_command == ADB_COMMAND_OKAY && !test->open_seen) {
		test->open_seen = true;
		test->open_local = usb_get_le32(&message.arg0);
	}

	if (!write && usb_get_le32(&message.command) == ADB_COMMAND_CNXN)
		test->valid = frame->payload &&
			memmem(frame->payload, frame->payload_length,
			       "delayed_ack", sizeof("delayed_ack") - 1);
	if (write) {
		test->valid &= frame->payload_length <= state->peer_payload &&
			      frame->payload_length <= ADB_MAX_PAYLOAD &&
			      !memcmp(frame->payload, test->data + test->sent,
				      frame->payload_length);
		test->sent += frame->payload_length;
		test->frames++;
	}
	state->tx_head = (state->tx_head + 1) % ADB_TX_QUEUE_DEPTH;
	state->tx_count--;
	state->tx_active = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (write) {
		uint32_t local = message.arg0;

		message.command = usb_cpu_to_le32(ADB_COMMAND_OKAY);
		message.arg0 = message.arg1;
		message.arg1 = local;
		(void)adb_protocol_receive(state, &message, NULL, 0);
	}
}

static void adb_test_large_payload(void)
{
	struct adb_large_test *test = zalloc(sizeof(*test));
	uint8_t *data = malloc(ADB_MAX_PAYLOAD);
	uint8_t *output = malloc(ADB_MAX_PAYLOAD);
	adb_state *state = test ? &test->state : NULL;
	size_t used = 0;

	check(test && data && output, "allocate large ADB protocol buffers");
	if (!test || !data || !output)
		goto done;
	spinlock_init(&state->tx_lock);
	adb_reverse_init(state);
	state->changed = (wait_queue)wait_queue_initiator("adbd-large-test");
	state->configured = state->no_auth = true;
	state->tx_notify = adb_large_notify;
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_CNXN),
		.arg0 = usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
		.arg1 = usb_cpu_to_le32(8192),
	};
	check(!adb_protocol_receive(state, &message, NULL, 0) &&
	      usb_get_le32(&state->tx_frames[0].message.arg1) == 1024U * 1024U,
	      "advertise the Android one MiB receive payload limit");
	memset(data, 'x', 8192);
	memcpy(data, "unsupported:", 12);
	data[8191] = 0;
	message.command = usb_cpu_to_le32(ADB_COMMAND_OPEN);
	message.arg0 = usb_cpu_to_le32(19);
	check(!adb_protocol_receive(state, &message, data, 8192) &&
	      state->sessions[0].destination &&
	      !memcmp(state->sessions[0].destination, data, 8192),
	      "accept and preserve an OPEN destination larger than four KiB");
	adb_sessions_stop(state);
	static const char service[] = "unsupported:";

	check(!adb_protocol_receive(state, &message, service, sizeof(service) - 1) &&
	      state->sessions[0].destination &&
	      !strcmp(state->sessions[0].destination, service),
	      "accept and terminate a modern OPEN destination without a trailing NUL");
	adb_sessions_stop(state);
	check(!adb_protocol_receive(state, &message, "x\0y", 3) &&
	      !state->sessions[0].active,
	      "reject an embedded NUL in an OPEN destination");
	{
		static const char shell[] = "shell:id";
		static const char status[] = "localabstract:auxinstall.status.v1;extra";
		size_t exact = sizeof("localabstract:auxinstall.status.v1") - 1;

		check(adb_destination_allowed(shell, 6) && !adb_destination_allowed(shell, 5),
		      "enforcing allow-list ignores bytes past the OPEN length");
		check(adb_destination_allowed("shell,v2,raw:id", 15) &&
		      adb_destination_allowed("exec:id", 7) &&
		      !adb_destination_allowed("sync:", 5),
		      "enforcing allow-list accepts only shell and exec destinations");
		check(adb_destination_allowed(status, exact) &&
		      !adb_destination_allowed(status, exact - 1) &&
		      !adb_destination_allowed(status, sizeof(status) - 1),
		      "enforcing allow-list matches the status endpoint exactly");
	}
	adb_session *s = &state->sessions[1];

	s->state = state;
	s->active = true;
	s->stopped = false;
	s->local_id = 3;
	s->remote_id = 7;
	for (size_t i = 0; i < ADB_MAX_PAYLOAD; i++)
		data[i] = i ^ (i >> 8);
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(3),
	};
	check(!adb_protocol_receive(state, &message, data, ADB_MAX_PAYLOAD) &&
	      !adb_stream_read(s, output, ADB_MAX_PAYLOAD, &used, false) &&
	      used == ADB_MAX_PAYLOAD && !memcmp(output, data, used),
	      "receive and acknowledge a full one MiB WRTE without truncation");
	test->data = data;
	test->valid = true;
	check(!adb_stream_write(s, data, 65553) && test->valid &&
	      test->sent == 65553 && test->frames == 9,
	      "send large WRTE frames while honoring the peer payload and acknowledgements");
	state->peer_payload = 1024;
	test->sent = test->frames = 0;
	check(!adb_stream_write(s, data, 4097) && test->valid &&
	      test->sent == 4097 && test->frames == 5,
	      "retain small legacy host payload limits when sending a large stream");
	state->peer_payload = ADB_MAX_PAYLOAD;
	test->sent = test->frames = 0;
	check(!adb_stream_write(s, data, ADB_MAX_PAYLOAD) && test->valid &&
	      test->sent == ADB_MAX_PAYLOAD && test->frames == 1,
	      "send a complete negotiated payload with a single WRTE acknowledgement");
done:
	if (state) {
		adb_sessions_stop(state);
		adb_tx_buffers_free(state);
	}
	free(output);
	free(data);
	free(test);
}

static void adb_test_delayed_window(void)
{
	struct adb_large_test *test = zalloc(sizeof(*test));
	adb_state *state = test ? &test->state : NULL;
	uint8_t *data = malloc(ADB_MAX_PAYLOAD);
	static const char banner[] =
		"host::features=shell_v2,cmd,delayed_ack";
	static const char destination[] = "shell:id";
	adb_message message;
	const size_t half = ADB_MAX_PAYLOAD / 2;
	bool accepted = true;

	check(test && data, "allocate delayed acknowledgement window buffers");
	if (!test || !data)
		goto done;
	spinlock_init(&state->tx_lock);
	adb_reverse_init(state);
	state->changed = (wait_queue)wait_queue_initiator("adbd-delay-test");
	state->configured = state->no_auth = true;
	state->tx_notify = adb_large_notify;
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_CNXN),
		.arg0 = usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
		.arg1 = usb_cpu_to_le32(ADB_MAX_PAYLOAD),
	};
	check(!adb_protocol_receive(state, &message, banner, sizeof(banner) - 1),
		"prepare a delayed acknowledgement peer");
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_OPEN),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(32U * ADB_MAX_PAYLOAD),
		.data_length = usb_cpu_to_le32(sizeof(destination) - 1),
	};
	check(!adb_protocol_receive(state, &message, destination,
				   sizeof(destination) - 1) && test->open_seen,
		"open a delayed stream with the AOSP 32 MiB window");
	adb_sessions_stop(state);
	adb_session *session = &state->sessions[0];
	session->state = state;
	session->active = true;
	session->stopped = false;
	session->finished = false;
	session->close_requested = false;
	session->input_closed = false;
	session->delayed_ack = true;
	session->rx_window = ADB_DELAYED_ACK_INITIAL;
	session->local_id = test->open_local;
	session->remote_id = 7;
	for (size_t i = 0; i < ADB_MAX_PAYLOAD; i++)
		data[i] = (uint8_t)(i ^ (i >> 9));
	message = (adb_message){
		.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(test->open_local),
	};
	message.data_length = usb_cpu_to_le32((uint32_t)half);
	accepted &= !adb_protocol_receive(state, &message, data, half);
	message.data_length = usb_cpu_to_le32(ADB_MAX_PAYLOAD);
	for (unsigned int i = 0; i < 3; i++)
		accepted &= !adb_protocol_receive(state, &message, data,
						 ADB_MAX_PAYLOAD);
	accepted &= !adb_protocol_receive(state, &message, data, ADB_MAX_PAYLOAD);
	check(accepted, "accept a delayed frame that crosses the initial window");
	/* The host sends the rest of a closed socket without regard to the window. */
	check(!adb_protocol_receive(state, &message, data, ADB_MAX_PAYLOAD) &&
		      !session->stopped && session->rx_used == 5U * ADB_MAX_PAYLOAD + half,
	      "take in what is beyond the window while no stream has reserved the space");
	state->delayed_rx_committed = ADB_DELAYED_RX_GLOBAL_SIZE;
	check(!adb_protocol_receive(state, &message, data, ADB_MAX_PAYLOAD) &&
		test->last_command == ADB_COMMAND_CLSE,
		"close only the stream after the next delayed frame overflows");
done:
	if (state) {
		adb_sessions_stop(state);
		adb_tx_buffers_free(state);
	}
	free(data);
	free(test);
}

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

int adb_test_authorize(adb_state *state, uint64_t id, bool allow)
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
		r = selftest_wait_call(conn, state->auth_path, "Authorize", value,
				     length, reply, sizeof(reply), &used, &status,
				     0);
	if (conn)
		ipcbus_kconn_destroy(conn);
	ipcbus_writer_fini(&writer);
	return r ? r : -status;
}

static int adb_test_authorize_as(adb_state *state, uid_t uid, uint64_t caps,
                                 uint8_t role, const char *role_unit,
                                 uint64_t id, bool allow)
{
	perm_cred cred = {
		.uid = uid,
		.gid = uid,
		.caps = caps,
		.role = role,
	};
	ipcbus_kread read = {
		.uid = uid,
		.gid = uid,
		.pid = 42,
		.tgid = 42,
		.kernel = false,
	};
	ipcbus_sender who = {
		.role = role,
		.pid = 42,
		.tgid = 42,
		.uid = uid,
		.gid = uid,
		.caps = caps,
	};
	ipcbus_writer writer;
	ipcbus_method *method = NULL;
	uint64_t data[16];
	const void *value;
	size_t length;
	int result;

	if (role_unit) {
		strlcpy(cred.unit, role_unit, sizeof(cred.unit));
		strlcpy(cred.role_unit, role_unit, sizeof(cred.role_unit));
		strlcpy(who.role_unit, role_unit, sizeof(who.role_unit));
	}
	security_subject_capture(NULL, &cred.security);
	ipcbus_writer_init(&writer, data, sizeof(data));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id");
	ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "allow");
	ipcbus_write_bool(&writer, allow);
	ipcbus_write_map_end(&writer);
	result = ipcbus_writer_finish(&writer, &value, &length);
	if (!result)
		result = ipcbus_call_lookup(state->auth_path, "Authorize",
		                            NULL, &method);
	if (!result) {
		ipcbus_kcall call = {
			.req = value,
			.req_len = length,
			.who = who,
			.read = &read,
			.cred = &cred,
		};
		int32_t status = 0;

		result = ipcbus_kmethod_invoke(method, &call, &status);
		if (!result)
			result = status;
	}
	if (method)
		ipcbus_method_put(method);
	ipcbus_writer_fini(&writer);
	return result;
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
	state->challenge_pending = true;
	state->tx_count = 0;
	state->tx_active = false;
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_AUTH),
		.arg0 = usb_cpu_to_le32(ADB_AUTH_SIGNATURE),
	};
	check(!adb_protocol_receive(state, &message, adb_test_signature,
				    sizeof(adb_test_signature)) &&
		      state->auth_attempt_count == 1,
	      "remember a host signature while its key is unknown");
	message.arg0 = usb_cpu_to_le32(ADB_AUTH_RSAPUBLICKEY);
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
	state->auth_attempt_count = 1;
	(void)adb_auth_offer(state, key, sizeof(key));
	state->auth_deadline = 0;
	check(adb_test_authorize(state, state->auth_id, true) == ESTALE &&
		      !adb_auth_take(state),
	      "the kernel rejects an expired approval even when the portal is stalled");
	adb_auth_reset(state);
	state->auth_attempt_count = 1;
	check(!adb_auth_offer(state, key, sizeof(key)) &&
		      !adb_test_authorize(state, state->auth_id, true) &&
		      !state->connected && adb_auth_take(state) &&
		      !adb_auth_take(state),
	      "portal acceptance is consumed once by the USB worker");
	adb_auth_reset(state);
	state->auth_attempt_count = 1;
	(void)adb_auth_offer(state, key, sizeof(key));
	id = state->auth_id;
	state->configured = false;
	adb_auth_cancel(state);
	check(!state->auth_id && state->auth_attempt_count == 1 &&
		      adb_auth_offer(state, key, sizeof(key)) == ESHUTDOWN,
	      "transport cancellation revokes the request without racing receive signature state");
	check(adb_test_authorize(state, id, true) == ESTALE,
	      "disconnect invalidates an outstanding host authorization");
	adb_auth_reset(state);
	state->configured = true;
	state->auth_attempt_count = 1;
	check(!adb_auth_offer(state, key, sizeof(key)) && state->auth_id,
	      "prepare a pending authorization for caller policy checks");
	id = state->auth_id;
	/* Reach the handler gate as the kernel; it must still deny root. */
	check(adb_test_authorize_as(state, 0,
	      (1ULL << NS_CAP_SYS_ADMIN) | (1ULL << NS_CAP_IPC_OWNER),
	      AUX_ROLE_NONE, NULL, id, false) == -EACCES && state->auth_id == id,
	      "ADB authorization rejects root with CAP_SYS_ADMIN");
	check(adb_test_authorize_as(state, IPCBUS_UID_USBD, 0,
	      AUX_ROLE_NONE, NULL, id, false) == -EACCES && state->auth_id == id,
	      "ADB authorization rejects uid 3006 without the usbd role");
	check(!adb_test_authorize_as(state, IPCBUS_UID_USBD, 0,
	      AUX_ROLE_SERVICE, "usbd", id, false) &&
	      !state->auth_id && !state->auth_allow && !state->connected &&
	      !adb_auth_take(state),
	      "ADB authorization accepts uid 3006 with the usbd role");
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
	adb_test_shell_identity_transition();
	test_usb_adb_shell();
	adb_test_large_payload();
	adb_test_delayed_window();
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
	adb_reverse_init(state);
	state->configured = state->connected = true;
	check(!adb_reverse_test_spec_limits(state),
	      "reverse accepts a full socket name independently of the spec limit");
	check(!adb_reverse_test_setup_cleanup(state),
	      "reverse setup failures release rule-owned shutdown events");
	check(!adb_reverse_test_accept_error(state),
	      "a reverse accept error disables its rule");
	check(!adb_reverse_test_idle_cpu(state),
	      "an idle reverse listener waits instead of spinning");
	check(!adb_reverse_test_idle_wait(state),
	      "an idle reverse listener sleeps without a timer and wakes on close");
	check(!adb_reverse_test_shutdown_event(state),
	      "a shutdown event releases an idle localabstract reverse listener");
	check(!adb_forward_test_timeout_cleanup(),
	      "a join timeout releases bridge streams and buffers");
	state->connected = false;
	check(!adb_auth_challenge(state) && state->challenge_pending &&
		      state->tx_count == 1 &&
		      usb_get_le32(&state->tx_frames[0].message.command) ==
			      ADB_COMMAND_AUTH,
	      "generate an ADB auth token immediately without hardware entropy");
	state->tx_count = 0;
	state->tx_active = false;
	state->tx_stage = ADB_TX_HEADER;
	state->challenge_pending = false;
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
	{
		static const char delayed_banner[] =
			"host::features=shell_v2,cmd,delayed_ack";
		struct adb_large_test *delayed_test = zalloc(sizeof(*delayed_test));
		adb_state *delayed_state = delayed_test ? &delayed_test->state : NULL;
		adb_message delayed = {
			.command = usb_cpu_to_le32(ADB_COMMAND_CNXN),
			.arg0 = usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
			.arg1 = usb_cpu_to_le32(ADB_MAX_PAYLOAD),
			.data_length = usb_cpu_to_le32(sizeof(delayed_banner) - 1),
		};

		if (delayed_state) {
			spinlock_init(&delayed_state->tx_lock);
			adb_reverse_init(delayed_state);
			delayed_state->changed =
				(wait_queue)wait_queue_initiator("adbd-delayed-test");
			delayed_state->configured = delayed_state->no_auth = true;
			delayed_state->tx_notify = adb_large_notify;
		}
		check(delayed_state &&
			  !adb_protocol_receive(delayed_state, &delayed, delayed_banner,
						 sizeof(delayed_banner) - 1) &&
			  delayed_state->connected && delayed_test->valid,
			      "negotiate delayed acknowledgements with a capable peer");
		check(delayed_state && !adb_reverse_test_delayed_session(delayed_state),
		      "a reverse stream follows the negotiated delayed acknowledgements");
		if (delayed_state) {
			adb_tx_buffers_free(delayed_state);
			free(delayed_test);
		}
	}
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
	check(!adb_protocol_receive(state, &message, "x", 1) && s->received == 6 &&
		      s->rx_used == 1 && state->tx_count == count,
	      "queue an early ADB write behind the service input");
	check(!adb_stream_read(s, output, 2, &used, false) && used == 2 &&
		      !memcmp(output, "ab", 2) && state->tx_count == count,
	      "partially consume ADB input while preserving transport backpressure");
	check(!adb_stream_read(s, output, sizeof(output), &used, false) &&
		      used == 4 && !memcmp(output, "cdef", 4) &&
		      state->tx_count == count + 1 &&
		      usb_get_le32(&state->tx_frames[count].message.command) ==
			      ADB_COMMAND_OKAY,
	      "acknowledge exactly the completed ADB input frame");
	check(!adb_stream_read(s, output, sizeof(output), &used, false) &&
		      used == 1 && output[0] == 'x' && !s->received && !s->rx_head &&
		      !s->rx_used && !state->delayed_rx_allocated &&
		      state->tx_count == count + 2,
	      "read and acknowledge the early ADB write after it");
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

			selftest_wait_while(!blocked) {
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
	adb_sessions_stop(state);
	free(state);
}
