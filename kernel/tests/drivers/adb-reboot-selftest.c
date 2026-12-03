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
