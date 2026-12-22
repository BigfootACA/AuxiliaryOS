// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "adb-reboot-test"
#include "../../drivers/usb/gadget/adb/adb.h"
#include <kernel/tests/selftest.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <stdlib.h>
#include <string.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
	return success;
}

static int run_reboot_request(bool stopped, bool root, bool stopped_by_unroot)
{
	adb_state *state = zalloc(sizeof(*state));
	adb_session *session = zalloc(sizeof(*session));
	int r = ENOMEM;

	if (!state || !session)
		goto done;
	state->configured = true;
	session->state = state;
	session->stopped = stopped;
	session->stopped_by_unroot = stopped_by_unroot;
	session->root = root;
	session->destination = strdup("reboot:--wtmp-only");
	if (!session->destination)
		goto done;
	r = adb_shell_service(session);
done:
	if (session)
		free(session->destination);
	free(session);
	free(state);
	return r;
}

static int selftest(void)
{
	if (cmdline_lookup("adb_reboot_test") < 0)
		return ENOTSUP;
	passed = failed = 0;
	check(!run_reboot_request(true, false, false),
	      "an unrooted reboot request survives its ADB session going away");
	check(!run_reboot_request(true, true, false),
	      "a root reboot request survives a transport disconnect");
	check(run_reboot_request(true, true, true) == ESHUTDOWN,
	      "a root reboot request closes when adb unroot stops its session");
	check(!run_reboot_request(false, false, false),
	      "a reboot request still completes with a live ADB session");
	log_info("ADB reboot self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(adb_reboot, "adb-reboot",
			 "ADB reboot request session lifetime",
			 selftest, SELFTEST_ALLOW_ENOTSUP);

struct adb_mac_probe {
	adb_state state;
	char context[96];
	size_t length;
	bool overflow;
};

static void adb_mac_ack(adb_state *state)
{
	struct adb_mac_probe *probe = container_of(state, struct adb_mac_probe, state);
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	adb_tx_frame *frame = &state->tx_frames[state->tx_head];

	if (usb_get_le32(&frame->message.command) == ADB_COMMAND_WRTE) {
		if (frame->payload_length <= sizeof(probe->context) - probe->length) {
			memcpy(probe->context + probe->length, frame->payload, frame->payload_length);
			probe->length += frame->payload_length;
		} else {
			probe->overflow = true;
		}
		state->sessions[0].waiting_ack = false;
	}
	state->tx_head = (state->tx_head + 1) % ADB_TX_QUEUE_DEPTH;
	state->tx_count--;
	state->tx_active = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
}

static int adb_mac_shell_test(void)
{
	char command[] = "shell,raw:exec /bin/role-probe --mac-context";
	static const char expected[] = "system_u:system_r:adb_shell_t:s0";
	struct adb_mac_probe *probe = zalloc(sizeof(*probe));
	int r;

	if (!probe)
		return ENOMEM;
	adb_state *state = &probe->state;
	adb_session *session = &state->sessions[0];
	spinlock_init(&state->tx_lock);
	state->changed = (wait_queue)wait_queue_initiator("adb-mac-test");
	state->configured = state->connected = true;
	state->peer_payload = sizeof(probe->context);
	state->tx_notify = adb_mac_ack;
	session->state = state;
	session->local_id = 3;
	session->remote_id = 7;
	session->active = true;
	session->destination = command;
	r = adb_shell_service(session);
	if (r || probe->overflow || probe->length != sizeof(expected) ||
	    memcmp(probe->context, expected, sizeof(expected))) {
		log_error("ADB shell MAC context mismatch (error %d, length %zu)", r, probe->length);
		r = EIO;
	} else {
		log_info("ADB shell MAC context passed");
	}
	free(probe);
	return r;
}

REGISTER_DRIVER_SELFTEST(adb_mac_shell, "adb-mac-shell", "ADB shell MAC domain",
			 adb_mac_shell_test, SELFTEST_EXPLICIT);
