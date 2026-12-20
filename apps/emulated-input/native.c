/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.emulated-input. */

#include <emulated-input.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdlib.h>

struct emu_state {
	emulated_input_client client;
	bool opened;
};

static int emu_ensure_open(struct emu_state *st)
{
	if (st->opened)
		return 0;
	if (emulated_input_client_open(&st->client, NULL) < 0)
		return -1;
	st->opened = true;
	return 0;
}

static int emu_tap_key(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct emu_state *st = script_call_data(s);
	int64_t code = 0;
	emulated_input_event down[2], up[2];

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &code) || code <= 0 ||
	    code > 0xffff) {
		errno = EINVAL;
		return -1;
	}
	if (emu_ensure_open(st) < 0)
		return -1;
	down[0] = (emulated_input_event) {
		.type = EV_KEY, .code = (uint16_t)code, .value = 1,
	};
	down[1] = (emulated_input_event) {
		.type = EV_SYN, .code = SYN_REPORT, .value = 0,
	};
	up[0] = (emulated_input_event) {
		.type = EV_KEY, .code = (uint16_t)code, .value = 0,
	};
	up[1] = (emulated_input_event) {
		.type = EV_SYN, .code = SYN_REPORT, .value = 0,
	};
	if (emulated_input_client_send(&st->client, down, 2) < 0)
		return -1;
	return emulated_input_client_send(&st->client, up, 2);
}

static const script_api emu_apis[] = {
	{"emu.tap_key", "i", '-', emu_tap_key},
};

static void emu_fini(void *opaque)
{
	struct emu_state *st = opaque;

	if (!st)
		return;
	if (st->opened)
		emulated_input_client_close(&st->client);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct emu_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	if (host->register_apis(host->ctx, emu_apis,
				sizeof(emu_apis) / sizeof(*emu_apis), st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = emu_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
