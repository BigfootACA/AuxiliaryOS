/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The C calculator's keyboard, pressing the keys of its view. */

#include <calculator-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/wm-client.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdlib.h>
#include <sys/un.h>

/* The key widgets of calculator.xml, by action. */
static const char *const calculator_keys[] = {
	[CALCULATOR_ACTION_DIGIT_0] = "key_0",
	[CALCULATOR_ACTION_DIGIT_1] = "key_1",
	[CALCULATOR_ACTION_DIGIT_2] = "key_2",
	[CALCULATOR_ACTION_DIGIT_3] = "key_3",
	[CALCULATOR_ACTION_DIGIT_4] = "key_4",
	[CALCULATOR_ACTION_DIGIT_5] = "key_5",
	[CALCULATOR_ACTION_DIGIT_6] = "key_6",
	[CALCULATOR_ACTION_DIGIT_7] = "key_7",
	[CALCULATOR_ACTION_DIGIT_8] = "key_8",
	[CALCULATOR_ACTION_DIGIT_9] = "key_9",
	[CALCULATOR_ACTION_DECIMAL] = "key_decimal",
	[CALCULATOR_ACTION_ADD] = "key_add",
	[CALCULATOR_ACTION_SUBTRACT] = "key_subtract",
	[CALCULATOR_ACTION_MULTIPLY] = "key_multiply",
	[CALCULATOR_ACTION_DIVIDE] = "key_divide",
	[CALCULATOR_ACTION_LEFT_PAREN] = "key_left",
	[CALCULATOR_ACTION_RIGHT_PAREN] = "key_right",
	[CALCULATOR_ACTION_EQUALS] = "key_equals",
	[CALCULATOR_ACTION_CLEAR] = "key_clear",
	[CALCULATOR_ACTION_BACKSPACE] = "key_backspace",
	[CALCULATOR_ACTION_SIGN_TOGGLE] = "key_sign",
	[CALCULATOR_ACTION_PERCENT] = "key_percent",
};

struct calculator_app_state {
	struct aux_app_native_host host;
	calculator_keyboard keyboard;
	uint64_t watch_id;
	uint32_t window_id;
	bool fullscreen;
};

static void calculator_show_fullscreen(struct calculator_app_state *state)
{
	char path[sizeof(((struct sockaddr_un *)0)->sun_path)];

	if (!state->fullscreen || state->window_id == WINDOW_UAPI_ID_AUTO ||
	    gui_wm_client_path(0, path, sizeof(path)) < 0)
		return;
	state->fullscreen = false;
	(void)gui_wm_client_show_fullscreen(path, state->window_id);
}

/* A key with an action is kept from the widgets: Enter would press the focused one too. */
static bool calculator_input(const struct window_event *event, void *opaque)
{
	struct calculator_app_state *state = opaque;
	calculator_action action;
	lv_obj_t *button;
	int result;

	if (event->window_id != WINDOW_UAPI_ID_AUTO) {
		state->window_id = event->window_id;
		calculator_show_fullscreen(state);
	}
	if (event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT ||
	    event->type == WINDOW_EVENT_KEYBOARD_RESET)
		calculator_keyboard_reset(&state->keyboard);
	if (event->type != WINDOW_EVENT_KEYBOARD_KEY)
		return false;
	/* Space would press the focused key; the C calculator's keys take no focus. */
	if (event->input.input_type == EV_KEY && event->input.input_code == KEY_SPACE)
		return true;
	result = calculator_keyboard_translate(&state->keyboard,
		event->input.input_code, event->input.input_value, &action);
	if (result == CALCULATOR_KEY_QUIT) {
		(void)state->host.emit_event(state->host.ctx,
			"on_calculator_quit", "", "quit", "");
		return true;
	}
	if (result != CALCULATOR_KEY_ACTION)
		return false;
	button = state->host.find_widget(state->host.ctx, calculator_keys[action]);
	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_CLICKED, NULL);
	state->host.request_redraw(state->host.ctx);
	return true;
}

static int calculator_fullscreen(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct calculator_app_state *state = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!state) {
		errno = EINVAL;
		return -1;
	}
	state->fullscreen = true;
	calculator_show_fullscreen(state);
	return 0;
}

static const script_api calculator_apis[] = {
	{ "calc.fullscreen", "", '-', calculator_fullscreen },
};

static void calculator_fini(void *opaque)
{
	struct calculator_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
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
	    !host->register_apis || !host->watch_window || !host->emit_event ||
	    !host->find_widget || !host->request_redraw) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	state->window_id = WINDOW_UAPI_ID_AUTO;
	calculator_keyboard_reset(&state->keyboard);
	if (host->register_apis(host->ctx, calculator_apis,
			sizeof(calculator_apis) / sizeof(*calculator_apis), state) < 0 ||
	    host->watch_window(host->ctx, calculator_input, state,
			&state->watch_id) < 0) {
		calculator_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = calculator_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
