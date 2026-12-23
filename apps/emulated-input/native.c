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

static int emu_describe(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *map, *keys, *modifiers;
	const emulated_input_key_spec *key_specs;
	const emulated_input_modifier_spec *modifier_specs;
	size_t key_count, modifier_count;

	(void)s;
	(void)args;
	(void)count;
	key_specs = emulated_input_key_specs(&key_count);
	modifier_specs = emulated_input_modifier_specs(&modifier_count);
	map = ipcbus_value_map();
	keys = ipcbus_value_array();
	modifiers = ipcbus_value_array();
	if (!map || !keys || !modifiers) {
		ipcbus_value_free(map);
		ipcbus_value_free(keys);
		ipcbus_value_free(modifiers);
		errno = ENOMEM;
		return -1;
	}
	for (size_t index = 0; index < key_count; index++) {
		ipcbus_value *item = ipcbus_value_map();

		if (!item || emu_set_string(item, "label", key_specs[index].label) < 0 ||
			emu_set_int(item, "code", key_specs[index].code) < 0 ||
			ipcbus_value_append(keys, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(map);
			ipcbus_value_free(keys);
			ipcbus_value_free(modifiers);
			errno = ENOMEM;
			return -1;
		}
	}
	for (size_t index = 0; index < modifier_count; index++) {
		ipcbus_value *item = ipcbus_value_map();

		if (!item || emu_set_string(item, "label", modifier_specs[index].label) < 0 ||
			emu_set_int(item, "modifier", modifier_specs[index].modifier) < 0 ||
			ipcbus_value_append(modifiers, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(map);
			ipcbus_value_free(keys);
			ipcbus_value_free(modifiers);
			errno = ENOMEM;
			return -1;
		}
	}
	if (ipcbus_value_set(map, "keys", keys) < 0 ||
		ipcbus_value_set(map, "modifiers", modifiers) < 0) {
		ipcbus_value_free(map);
		ipcbus_value_free(keys);
		ipcbus_value_free(modifiers);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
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
		emu_set_int(map, "error", error) < 0 ||
		emu_set_string(map, "error_text", error ? strerror(error) : "") < 0 ||
		emu_set_string(map, "device", st->opened ? st->client.device : "") < 0 ||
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

struct touch_list_state {
	ipcbus_value *items;
};

static void emu_show_touch(
	void *opaque, const char *path, const char *name,
	const emulated_input_touch_caps *caps
)
{
	struct touch_list_state *state = opaque;
	ipcbus_value *item = ipcbus_value_map();

	if (!item)
		return;
	if (emu_set_string(item, "path", path) < 0 ||
		emu_set_string(item, "name", name) < 0 ||
		emu_set_bool(item, "multitouch", caps->multitouch) < 0 ||
		emu_set_int(item, "x_min", caps->x_min) < 0 ||
		emu_set_int(item, "x_max", caps->x_max) < 0 ||
		emu_set_int(item, "y_min", caps->y_min) < 0 ||
		emu_set_int(item, "y_max", caps->y_max) < 0 ||
		emu_set_bool(item, "has_touch_key", caps->has_touch_key) < 0 ||
		ipcbus_value_append(state->items, item) < 0)
		ipcbus_value_free(item);
}

static int emu_touch_devices(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *items;
	struct touch_list_state state;

	(void)s;
	(void)args;
	(void)count;
	items = ipcbus_value_array();
	if (!items) {
		errno = ENOMEM;
		return -1;
	}
	state.items = items;
	if (emulated_input_list_touch(emu_show_touch, &state, false) < 0) {
		ipcbus_value_free(items);
		return -1;
	}
	result->value = items;
	return 0;
}

static int emu_gesture(
	struct script *s, script_value *args, size_t count,
	script_value *result, bool swipe
)
{
	emulated_input_gesture_request request = { .swipe = swipe };
	const char *device;
	unsigned offset;
	int64_t value;

	(void)s;
	(void)count;
	(void)result;
	device = ipcbus_value_as_string(args[0].value, NULL);
	if (!device) {
		errno = EINVAL;
		return -1;
	}
	if (!device[0])
		device = NULL;
	offset = 1U;
	request.device = device;
	if (!ipcbus_value_as_int(args[offset].value, &value) || value < INT32_MIN ||
		value > INT32_MAX)
		return errno = EINVAL, -1;
	request.x1 = (int32_t)value;
	if (!ipcbus_value_as_int(args[offset + 1U].value, &value) || value < INT32_MIN ||
		value > INT32_MAX)
		return errno = EINVAL, -1;
	request.y1 = (int32_t)value;
	if (swipe) {
		if (!ipcbus_value_as_int(args[offset + 2U].value, &value) || value < INT32_MIN ||
			value > INT32_MAX)
			return errno = EINVAL, -1;
		request.x2 = (int32_t)value;
		if (!ipcbus_value_as_int(args[offset + 3U].value, &value) || value < INT32_MIN ||
			value > INT32_MAX)
			return errno = EINVAL, -1;
		request.y2 = (int32_t)value;
		if (!ipcbus_value_as_int(args[offset + 4U].value, &value) || value <
			EMULATED_INPUT_FRAME_MS || value > EMULATED_INPUT_SWIPE_MAX_MS)
			return errno = EINVAL, -1;
		request.ms = (unsigned)value;
	} else {
		request.x2 = request.x1;
		request.y2 = request.y1;
		request.ms = EMULATED_INPUT_TAP_MS;
	}
	return emulated_input_gesture_call(&request, NULL, 0);
}

static int emu_tap(struct script *s, script_value *args, size_t count,
	script_value *result)
{
	return emu_gesture(s, args, count, result, false);
}

static int emu_swipe(struct script *s, script_value *args, size_t count,
	script_value *result)
{
	return emu_gesture(s, args, count, result, true);
}

static const script_api emu_apis[] = {
	{"emu.describe", "", 'v', emu_describe},
	{"emu.status", "", 'v', emu_status},
	{"emu.press_key", "i", '-', emu_press_key},
	{"emu.modifier", "ib", '-', emu_modifier},
	{"emu.release", "", '-', emu_release},
	{"emu.touch_devices", "", 'v', emu_touch_devices},
	{"emu.tap", "sii", '-', emu_tap},
	{"emu.swipe", "siiiii", '-', emu_swipe},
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
