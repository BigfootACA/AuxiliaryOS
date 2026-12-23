/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The package's window holds the C editor's own UI and model. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-app-host.h>
#include <gui/text-editor.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <text-editor/text-editor-private.h>

struct text_editor_app_state {
	struct aux_app_native_host host;
	gui_text_editor_backend_ops backend;
	uint64_t watch_id;
	bool built;
	bool quit_sent;
};

/* A rebuild of the view deletes the widget and makes another. */
static void text_editor_deleted(lv_event_t *event)
{
	struct text_editor_app_state *state = lv_event_get_user_data(event);

	state->built = false;
}

static lv_obj_t *text_editor_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct text_editor_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	/* The editor is one document with one view. */
	if (!state || state->built || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(box, text_editor_deleted, LV_EVENT_DELETE, state);
	editor_build(box, NULL);
	state->built = true;
	return box;
}

/* The window's input, as the C program's event function gets it. */
static bool text_editor_input(const struct window_event *event, void *opaque)
{
	struct text_editor_app_state *state = opaque;

	if (!state->built)
		return false;
	if (editor_event(event, NULL) == AUX_LV_APP_EVENT_QUIT && !state->quit_sent)
		state->quit_sent = state->host.emit_event(state->host.ctx,
			"on_editor_quit", "", "quit", "") == 0;
	return false;
}

static int text_editor_open(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	gui_text_editor *editor = editor_model();
	struct stat info;

	(void)count;
	if (!state || !state->built || !path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	if (editor->mode != GUI_TEXT_EDITOR_MODE_EDIT)
		(void)gui_text_editor_dispatch(editor, GUI_TEXT_EDITOR_ACTION_CANCEL, NULL);
	if (gui_text_editor_modified(editor)) {
		/* Asks before the changes go. */
		(void)gui_text_editor_dispatch(editor, GUI_TEXT_EDITOR_ACTION_OPEN, path);
	} else {
		/* A new file starts empty, not with what was open. */
		if (stat(path, &info) < 0 && errno == ENOENT)
			(void)gui_text_editor_new_document(editor);
		if (editor_open_initial(path) < 0)
			text_editor_set_status(editor, "Open failed", errno);
	}
	editor_sync_now();
	result->value = ipcbus_value_bool(true);
	return 0;
}

/* Whether the window may close now; if not, the editor is asking. */
static int text_editor_close(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	gui_text_editor *editor = editor_model();
	bool close;

	(void)args;
	(void)count;
	if (!state) {
		errno = EINVAL;
		return -1;
	}
	close = !state->built || !gui_text_editor_modified(editor);
	if (!close && (editor->mode != GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD ||
		       editor->pending != GUI_TEXT_EDITOR_PENDING_QUIT)) {
		if (editor->mode != GUI_TEXT_EDITOR_MODE_EDIT)
			(void)gui_text_editor_dispatch(editor,
				GUI_TEXT_EDITOR_ACTION_CANCEL, NULL);
		(void)gui_text_editor_dispatch(editor, GUI_TEXT_EDITOR_ACTION_QUIT, NULL);
		editor_sync_now();
	}
	result->value = ipcbus_value_bool(close);
	return 0;
}

static const script_api text_editor_apis[] = {
	{ "txted.open", "s", 'v', text_editor_open },
	{ "txted.close", "", 'v', text_editor_close },
};

static void text_editor_fini(void *opaque)
{
	struct text_editor_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
	editor_ui_destroy();
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct text_editor_app_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget ||
	    !host->watch_window || !host->emit_event) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	state->backend = *gui_text_editor_posix_backend();
	state->backend.save = text_editor_atomic_save;
	if (editor_ui_init(&state->backend, NULL, 0) < 0) {
		free(state);
		return -1;
	}
	if (host->register_widget(host->ctx, "aux_text_editor",
			text_editor_create_widget, state) < 0 ||
	    host->register_apis(host->ctx, text_editor_apis,
			sizeof(text_editor_apis) / sizeof(*text_editor_apis), state) < 0 ||
	    host->watch_window(host->ctx, text_editor_input, state,
			&state->watch_id) < 0) {
		text_editor_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = text_editor_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
