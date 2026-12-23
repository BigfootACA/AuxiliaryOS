/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge to the calculator model shared with the built-in application. */

#include <calculator-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

struct calculator_app_state {
	calculator_model model;
	calculator_keyboard keyboard;
};

static struct calculator_app_state *calculator_state(struct script *script)
{
	return script_call_data(script);
}

static int calculator_snapshot(
	struct calculator_app_state *state, script_value *result, bool quit
)
{
	ipcbus_value *map;
	const char *error;

	if (!state || !(map = ipcbus_value_map())) {
		errno = ENOMEM;
		return -1;
	}
	error = calculator_error_text(state->model.error);
	if (ipcbus_value_set(map, "expression",
			ipcbus_value_string(calculator_model_expression(&state->model))) < 0 ||
	    ipcbus_value_set(map, "history",
			ipcbus_value_string(calculator_model_history(&state->model))) < 0 ||
	    ipcbus_value_set(map, "display",
			ipcbus_value_string(state->model.display)) < 0 ||
	    ipcbus_value_set(map, "error", ipcbus_value_string(error)) < 0 ||
	    ipcbus_value_set(map, "evaluated",
			ipcbus_value_bool(state->model.evaluated)) < 0 ||
	    ipcbus_value_set(map, "dirty", ipcbus_value_bool(state->model.dirty)) < 0 ||
	    ipcbus_value_set(map, "quit", ipcbus_value_bool(quit)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static int calculator_action_from_value(
	const ipcbus_value *value, calculator_action *action
)
{
	const char *name = ipcbus_value_as_string(value, NULL);
	struct action_name {
		const char *name;
		calculator_action action;
	};
	static const struct action_name names[] = {
		{ "clear", CALCULATOR_ACTION_CLEAR },
		{ "sign", CALCULATOR_ACTION_SIGN_TOGGLE },
		{ "percent", CALCULATOR_ACTION_PERCENT },
		{ "backspace", CALCULATOR_ACTION_BACKSPACE },
		{ "decimal", CALCULATOR_ACTION_DECIMAL },
		{ "add", CALCULATOR_ACTION_ADD },
		{ "subtract", CALCULATOR_ACTION_SUBTRACT },
		{ "multiply", CALCULATOR_ACTION_MULTIPLY },
		{ "divide", CALCULATOR_ACTION_DIVIDE },
		{ "left_paren", CALCULATOR_ACTION_LEFT_PAREN },
		{ "right_paren", CALCULATOR_ACTION_RIGHT_PAREN },
		{ "equals", CALCULATOR_ACTION_EQUALS },
	};

	if (!name || !action) {
		errno = EINVAL;
		return -1;
	}
	if (name[0] >= '0' && name[0] <= '9' && !name[1]) {
		*action = (calculator_action)(CALCULATOR_ACTION_DIGIT_0 +
			(name[0] - '0'));
		return 0;
	}
	for (size_t index = 0; index < sizeof(names) / sizeof(*names); index++)
		if (!strcmp(name, names[index].name)) {
			*action = names[index].action;
			return 0;
		}
	errno = EINVAL;
	return -1;
}

static int calculator_apply(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct calculator_app_state *state = calculator_state(script);
	calculator_action action;

	(void)count;
	if (!state || calculator_action_from_value(args[0].value, &action) < 0)
		return -1;
	if (calculator_model_apply(&state->model, action) < 0)
		return -1;
	return calculator_snapshot(state, result, false);
}

static int calculator_snapshot_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	return calculator_snapshot(calculator_state(script), result, false);
}

static int calculator_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct calculator_app_state *state = calculator_state(script);
	int64_t code, value;
	calculator_action action;
	int translated;
	bool quit = false;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &code) ||
	    !ipcbus_value_as_int(args[1].value, &value) || code < 0 ||
	    code > UINT16_MAX || value < INT32_MIN || value > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	translated = calculator_keyboard_translate(
		&state->keyboard, (uint16_t)code, (int32_t)value, &action);
	if (translated < 0)
		return -1;
	if (translated == CALCULATOR_KEY_QUIT)
		quit = true;
	else if (translated == CALCULATOR_KEY_ACTION &&
		 calculator_model_apply(&state->model, action) < 0)
		return -1;
	return calculator_snapshot(state, result, quit);
}

static const script_api calculator_apis[] = {
	{ "calc.apply", "s", 'v', calculator_apply },
	{ "calc.snapshot", "", 'v', calculator_snapshot_api },
	{ "calc.key", "ii", 'v', calculator_key },
};

static void calculator_fini(void *opaque)
{
	struct calculator_app_state *state = opaque;

	if (!state)
		return;
	calculator_model_destroy(&state->model);
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct calculator_app_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	calculator_model_init(&state->model);
	calculator_keyboard_reset(&state->keyboard);
	if (host->register_apis(
		host->ctx, calculator_apis,
		sizeof(calculator_apis) / sizeof(*calculator_apis), state) < 0) {
		calculator_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = calculator_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
