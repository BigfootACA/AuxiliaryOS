/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The package's window holds the C calendar's own UI and model. */

#include <calendar-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-app-host.h>
#include <stdlib.h>

struct calendar_app_state {
	struct aux_app_native_host host;
	calendar_ui ui;
	uint64_t watch_id;
	bool built;
};

/* A rebuild of the view deletes the widget and makes another. */
static void calendar_deleted(lv_event_t *event)
{
	struct calendar_app_state *state = lv_event_get_user_data(event);

	calendar_ui_destroy(&state->ui);
	state->built = false;
}

static lv_obj_t *calendar_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct calendar_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || state->built || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(box, calendar_deleted, LV_EVENT_DELETE, state);
	calendar_ui_build(box, &state->ui);
	state->built = true;
	return box;
}

/* The window's input, kept from the widgets where the C host keeps it. */
static bool calendar_input(const struct window_event *event, void *opaque)
{
	struct calendar_app_state *state = opaque;
	int result;

	if (!state->built)
		return false;
	result = calendar_ui_event(event, &state->ui);
	if (result == AUX_LV_APP_EVENT_QUIT)
		(void)state->host.emit_event(state->host.ctx,
			"on_calendar_quit", "", "quit", "");
	if (result != AUX_LV_APP_EVENT_REDRAW && result != AUX_LV_APP_EVENT_CONSUMED)
		return false;
	state->host.request_redraw(state->host.ctx);
	return true;
}

static void calendar_fini(void *opaque)
{
	struct calendar_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
	calendar_ui_destroy(&state->ui);
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct calendar_app_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_widget || !host->watch_window ||
	    !host->emit_event || !host->request_redraw) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	calendar_ui_init(&state->ui, calendar_today());
	if (host->register_widget(host->ctx, "aux_calendar",
			calendar_create_widget, state) < 0 ||
	    host->watch_window(host->ctx, calendar_input, state,
			&state->watch_id) < 0) {
		calendar_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = calendar_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
