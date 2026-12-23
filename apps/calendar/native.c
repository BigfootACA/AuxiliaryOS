/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Date calculations shared with the built-in calendar application. */

#include <calendar-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdint.h>
#include <stdlib.h>

struct calendar_app_state {
	struct aux_app_native_host host;
	calendar_ui ui;
};

static lv_obj_t *calendar_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct calendar_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_set_width(box, LV_PCT(100));
	lv_obj_set_height(box, LV_PCT(100));
	calendar_ui_build_surface(box, &state->ui);
	return box;
}

static void calendar_fini(void *opaque)
{
	struct calendar_app_state *state = opaque;

	if (!state)
		return;
	calendar_ui_destroy(&state->ui);
	free(state);
}

static int calendar_date_args(
	script_value *args, calendar_date *date
)
{
	int64_t year, month, day;

	if (!ipcbus_value_as_int(args[0].value, &year) ||
	    !ipcbus_value_as_int(args[1].value, &month) ||
	    !ipcbus_value_as_int(args[2].value, &day) || year < 1 ||
	    year > UINT16_MAX || month < 1 || month > UINT8_MAX || day < 1 ||
	    day > UINT8_MAX) {
		errno = EINVAL;
		return -1;
	}
	*date = (calendar_date){ (uint16_t)year, (uint8_t)month, (uint8_t)day };
	return 0;
}

static int calendar_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct calendar_app_state *state = script_call_data(script);
	int64_t code, value;
	struct window_event event = {
		.version = WINDOW_ABI_VERSION,
		.type = WINDOW_EVENT_KEYBOARD_KEY,
		.window_id = WINDOW_UAPI_ID_AUTO,
		.input = { .input_type = EV_KEY },
	};
	int handled;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &code) ||
		!ipcbus_value_as_int(args[1].value, &value) || code < 0 ||
		code > UINT16_MAX || value < INT32_MIN || value > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	event.input.input_code = (uint16_t)code;
	event.input.input_value = (int32_t)value;
	handled = calendar_ui_event(&event, &state->ui);
	if (handled < 0)
		return -1;
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
	result->value = ipcbus_value_int(handled);
	return 0;
}

static int calendar_month_days_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	int64_t year, month;

	(void)script;
	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &year) ||
	    !ipcbus_value_as_int(args[1].value, &month) || year < 1 ||
	    year > UINT16_MAX || month < 1 || month > UINT8_MAX) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_int(
		calendar_month_days((uint16_t)year, (uint8_t)month));
	return result->value ? 0 : -1;
}

static int calendar_weekday_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date;

	(void)script;
	(void)count;
	if (calendar_date_args(args, &date) < 0 || !calendar_date_valid(date)) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_int(calendar_weekday(date));
	return result->value ? 0 : -1;
}

static int calendar_valid_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date;

	(void)script;
	(void)count;
	if (calendar_date_args(args, &date) < 0)
		return -1;
	result->value = ipcbus_value_bool(calendar_date_valid(date));
	return result->value ? 0 : -1;
}

static int calendar_format_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date;
	char text[CALENDAR_TEXT_MAX];

	(void)script;
	(void)count;
	if (calendar_date_args(args, &date) < 0 ||
	    !calendar_format(date, text, sizeof(text))) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_string(text);
	return result->value ? 0 : -1;
}

static int calendar_today_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date = calendar_today();
	ipcbus_value *map;

	(void)script;
	(void)args;
	(void)count;
	if (!(map = ipcbus_value_map()))
		return -1;
	if (ipcbus_value_set(map, "year", ipcbus_value_int(date.year)) < 0 ||
	    ipcbus_value_set(map, "month", ipcbus_value_int(date.month)) < 0 ||
	    ipcbus_value_set(map, "day", ipcbus_value_int(date.day)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static const script_api calendar_apis[] = {
	{ "cal.key", "ii", 'v', calendar_key },
	{ "cal.month_days", "ii", 'v', calendar_month_days_api },
	{ "cal.weekday", "iii", 'v', calendar_weekday_api },
	{ "cal.valid", "iii", 'v', calendar_valid_api },
	{ "cal.format", "iii", 's', calendar_format_api },
	{ "cal.today", "", 'v', calendar_today_api },
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	{
		struct calendar_app_state *state = calloc(1, sizeof(*state));
		if (!state)
			return -1;
		state->host = *host;
		calendar_ui_init(&state->ui, calendar_today());
		if (host->register_widget(host->ctx, "aux_calendar",
				calendar_create_widget, state) < 0 ||
		    host->register_apis(
		host->ctx, calendar_apis,
		sizeof(calendar_apis) / sizeof(*calendar_apis), state) < 0) {
			calendar_fini(state);
			return -1;
		}
		if (fini_out)
			*fini_out = calendar_fini;
		if (opaque_out)
			*opaque_out = state;
	}
	return 0;
}
