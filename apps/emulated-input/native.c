/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.emulated-input. */

#include <emulated-input.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct emu_state {
	emulated_input_client client;
	emulated_input_model model;
	bool opened;
};

static int emu_ensure_open(struct emu_state *st)
{
	if (st->opened)
		return 0;
	if (emulated_input_client_open(&st->client, NULL) < 0)
		return -1;
	emulated_input_model_init(&st->model, emulated_input_client_send,
		&st->client);
	st->opened = true;
	return 0;
}

static int emu_set_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	/* A device may name itself in bytes that are not UTF-8. */
	if (!item)
		item = ipcbus_value_string("?");
	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int emu_set_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int emu_set_bool(ipcbus_value *map, const char *key, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int emu_status(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct emu_state *st = script_call_data(s);
	ipcbus_value *map;
	int error = 0;

	(void)args;
	(void)count;
	if (!st) {
		errno = EINVAL;
		return -1;
	}
	if (!st->opened && emu_ensure_open(st) < 0)
		error = errno ? errno : ENODEV;
	map = ipcbus_value_map();
	if (!map) {
		errno = ENOMEM;
		return -1;
	}
	if (emu_set_bool(map, "ready", st->opened) < 0 ||
		emu_set_string(map, "error_text", error ? strerror(error) : "") < 0 ||
		emu_set_string(map, "name", st->opened ? st->client.name : "") < 0 ||
		emu_set_int(map, "modifiers", st->model.modifiers) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static int emu_press_key(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct emu_state *st = script_call_data(s);
	int64_t code;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &code) || code < 0 ||
		code > KEY_MAX)
		return errno = EINVAL, -1;
	if (emu_ensure_open(st) < 0)
		return -1;
	return emulated_input_model_press_key(&st->model, (uint16_t)code);
}

static int emu_modifier(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct emu_state *st = script_call_data(s);
	int64_t modifier;
	bool pressed;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &modifier) ||
		!ipcbus_value_as_bool(args[1].value, &pressed) || modifier <= 0)
		return errno = EINVAL, -1;
	if (emu_ensure_open(st) < 0)
		return -1;
	return emulated_input_model_set_modifier(&st->model, (uint32_t)modifier,
		pressed);
}

static int emu_release(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct emu_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	if (!st || emu_ensure_open(st) < 0)
		return -1;
	return emulated_input_model_release_modifiers(&st->model);
}

static const script_api emu_apis[] = {
	{"emu.status", "", 'v', emu_status},
	{"emu.press_key", "i", '-', emu_press_key},
	{"emu.modifier", "ib", '-', emu_modifier},
	{"emu.release", "", '-', emu_release},
};

static void emu_fini(void *opaque)
{
	struct emu_state *st = opaque;

	if (!st)
		return;
	(void)emulated_input_model_release_modifiers(&st->model);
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
	st->client.bus = -1;
	emulated_input_model_init(&st->model, emulated_input_client_send,
		&st->client);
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
