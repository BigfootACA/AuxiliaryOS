/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The package's window holds the C clipboard's own UI and model. */

#include <clipboard-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/lvgl-app-host.h>
#include <stdlib.h>

struct clipboard_app_state {
	struct aux_app_native_host host;
	clipboard_ui ui;
	uint64_t watch_id;
	bool built;
};

/* The view is going, with every object the UI points at. */
static void clipboard_deleted(lv_event_t *event)
{
	struct clipboard_app_state *state = lv_event_get_user_data(event);

	state->ui.screen = state->ui.status = state->ui.list = NULL;
	state->ui.dialog = state->ui.dialog_text = state->ui.dialog_error = NULL;
	state->built = false;
}

static lv_obj_t *clipboard_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct clipboard_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || state->built || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(box, clipboard_deleted, LV_EVENT_DELETE, state);
	clipboard_ui_build(box, &state->ui);
	state->built = true;
	return box;
}

/* The window's input, as the C program's event function gets it. */
static bool clipboard_input(const struct window_event *event, void *opaque)
{
	struct clipboard_app_state *state = opaque;

	if (state->built &&
	    clipboard_ui_event(event, &state->ui) == AUX_LV_APP_EVENT_QUIT)
		(void)state->host.emit_event(state->host.ctx,
			"on_clipboard_quit", "", "quit", "");
	return false;
}

static void clipboard_fini(void *opaque)
{
	struct clipboard_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
	clipboard_ui_destroy(&state->ui);
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct clipboard_app_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_widget || !host->watch_window || !host->emit_event) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	clipboard_ui_init(&state->ui);
	state->ui.title = gettext("Clipboard");
	if (host->register_widget(host->ctx, "aux_clipboard",
			clipboard_create_widget, state) < 0 ||
	    host->watch_window(host->ctx, clipboard_input, state,
			&state->watch_id) < 0) {
		clipboard_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = clipboard_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
