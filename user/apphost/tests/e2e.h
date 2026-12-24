/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef APPHOST_TESTS_E2E_H
#define APPHOST_TESTS_E2E_H

/* A key as the window gets it, by its evdev number: the view first, then the focus. */
static int apphost_test_press(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_KEYBOARD_KEY,
		.input = {.input_type = EV_KEY},
	};
	aux_lv_window *window = aux_lv_window_for_display(lv_obj_get_display(lv_screen_active()));
	int64_t code = 0;
	(void)count; (void)result;
	if (!ipcbus_value_as_int(args[0].value, &code) || code <= 0 || code > KEY_MAX || !window) {
		errno = EINVAL;
		return -1;
	}
	event.input.input_code = (uint16_t)code;
	for (event.input.input_value = 1; event.input.input_value >= 0; event.input.input_value--)
		if (apphost_event(&event, script_call_data(script)) != AUX_LV_APP_EVENT_CONSUMED)
			aux_lv_window_inject_key(window, (uint16_t)code, event.input.input_value);
	return 0;
}

#endif
