/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The edit area and model of the built-in text editor, driven by the view. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/text-editor.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <text-editor/text-editor-private.h>

struct text_editor_app_state {
	struct aux_app_native_host host;
	gui_text_editor_backend_ops backend;
	gui_text_editor editor;
	text_editor_surface surface;
	uint64_t watch_id;
	bool reveal;
	bool sync_pending;
};

/* The script reads what it shows with txted.state once it hears of a change. */
static void text_editor_sync(void *opaque)
{
	struct text_editor_app_state *state = opaque;

	state->sync_pending = false;
	text_editor_surface_refresh(&state->surface, state->reveal);
	state->reveal = false;
	text_editor_surface_sync_ime(&state->surface);
	(void)state->host.emit_event(state->host.ctx,
		"on_editor_state", "", "value_changed", "");
}

static void text_editor_changed(bool reveal, void *opaque)
{
	struct text_editor_app_state *state = opaque;

	state->reveal |= reveal;
	if (state->sync_pending)
		return;
	state->sync_pending = lv_async_call(text_editor_sync, state) == LV_RESULT_OK;
}

static lv_obj_t *text_editor_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct text_editor_app_state *state = opaque;
	lv_obj_t *obj;

	(void)tag;
	/* The editor is one document with one view. */
	if (!state || state->surface.obj ||
	    !(obj = text_editor_surface_create(&state->surface, parent)))
		return NULL;
	lv_obj_set_width(obj, LV_PCT(100));
	lv_obj_set_flex_grow(obj, 1);
	lv_group_focus_obj(obj);
	text_editor_changed(true, state);
	return obj;
}

/* The window's input, as the C program's event function gets it. */
static bool text_editor_input(const struct window_event *event, void *opaque)
{
	struct text_editor_app_state *state = opaque;

	if (!state->surface.obj)
		return false;
	text_editor_surface_event(&state->surface, event);
	if (state->editor.quit_requested)
		text_editor_changed(false, state);
	return false;
}

static int text_editor_open(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	gui_text_editor *editor = &state->editor;
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	struct stat info;

	(void)count;
	(void)result;
	if (!path || !path[0]) {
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
		if (text_editor_open_path(editor, path) < 0)
			text_editor_set_status(editor, "Open failed", errno);
	}
	text_editor_changed(true, state);
	return 0;
}

/* Whether the window may close now; if not, the editor is asking. */
static int text_editor_close(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	gui_text_editor *editor = &state->editor;
	bool close;

	(void)args;
	(void)count;
	close = !state->surface.obj || !gui_text_editor_modified(editor);
	if (!close && (editor->mode != GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD ||
		       editor->pending != GUI_TEXT_EDITOR_PENDING_QUIT)) {
		if (editor->mode != GUI_TEXT_EDITOR_MODE_EDIT)
			(void)gui_text_editor_dispatch(editor,
				GUI_TEXT_EDITOR_ACTION_CANCEL, NULL);
		(void)gui_text_editor_dispatch(editor, GUI_TEXT_EDITOR_ACTION_QUIT, NULL);
		text_editor_changed(true, state);
	}
	result->value = ipcbus_value_bool(close);
	return result->value ? 0 : -1;
}

static int text_editor_action(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const struct {
		const char *name;
		gui_text_editor_action action;
	} actions[] = {
		{ "new", GUI_TEXT_EDITOR_ACTION_NEW },
		{ "open", GUI_TEXT_EDITOR_ACTION_OPEN },
		{ "save", GUI_TEXT_EDITOR_ACTION_SAVE },
		{ "save_as", GUI_TEXT_EDITOR_ACTION_SAVE_AS },
		{ "undo", GUI_TEXT_EDITOR_ACTION_UNDO },
		{ "redo", GUI_TEXT_EDITOR_ACTION_REDO },
		{ "find", GUI_TEXT_EDITOR_ACTION_FIND },
		{ "replace", GUI_TEXT_EDITOR_ACTION_REPLACE },
		{ "copy", GUI_TEXT_EDITOR_ACTION_COPY },
		{ "cut", GUI_TEXT_EDITOR_ACTION_CUT },
		{ "paste", GUI_TEXT_EDITOR_ACTION_PASTE },
	};
	struct text_editor_app_state *state = script_call_data(script);
	const char *name = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	for (size_t index = 0; name && index < sizeof(actions) / sizeof(*actions); index++) {
		if (strcmp(name, actions[index].name))
			continue;
		(void)gui_text_editor_dispatch(&state->editor, actions[index].action, NULL);
		text_editor_changed(true, state);
		return 0;
	}
	errno = EINVAL;
	return -1;
}

/* A button of the prompt: "accept", "secondary" or "cancel". */
static int text_editor_control(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	const char *response = ipcbus_value_as_string(args[0].value, NULL);
	const char *text = ipcbus_value_as_string(args[1].value, NULL);
	text_editor_dialog_control control = TEXT_EDITOR_DIALOG_CANCEL;

	(void)count;
	(void)result;
	if (!response || !text) {
		errno = EINVAL;
		return -1;
	}
	if (!strcmp(response, "accept"))
		control = TEXT_EDITOR_DIALOG_PRIMARY;
	else if (!strcmp(response, "secondary"))
		control = TEXT_EDITOR_DIALOG_SECONDARY;
	else
		text = NULL;
	text_editor_answer(&state->editor, control, text);
	text_editor_changed(true, state);
	return 0;
}

static int text_editor_state(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = script_call_data(script);
	gui_text_editor *editor = &state->editor;
	gui_text_editor_mode mode = editor->mode;
	const char *label = text_editor_prompt_label(mode);
	const char *accept = text_editor_dialog_primary_label(mode);
	const char *secondary = text_editor_dialog_secondary_label(mode);
	char position[64];
	ipcbus_value *map;

	(void)args;
	(void)count;
	text_editor_position(editor, position, sizeof(position));
	if (!(map = ipcbus_value_map()))
		return -1;
	if (ipcbus_value_set(map, "modified",
			ipcbus_value_bool(gui_text_editor_modified(editor))) < 0 ||
	    ipcbus_value_set(map, "name",
			ipcbus_value_string(text_editor_name(editor))) < 0 ||
	    ipcbus_value_set(map, "status", ipcbus_value_string(
			editor->status[0] ? editor->status : editor->path)) < 0 ||
	    ipcbus_value_set(map, "error", ipcbus_value_bool(
			editor->status[0] && editor->status_code)) < 0 ||
	    ipcbus_value_set(map, "position", ipcbus_value_string(position)) < 0 ||
	    ipcbus_value_set(map, "undo",
			ipcbus_value_bool(editor->history.index > 0)) < 0 ||
	    ipcbus_value_set(map, "redo", ipcbus_value_bool(
			editor->history.index < editor->history.count)) < 0 ||
	    ipcbus_value_set(map, "mode", ipcbus_value_int(mode)) < 0 ||
	    ipcbus_value_set(map, "editing", ipcbus_value_bool(
			mode == GUI_TEXT_EDITOR_MODE_EDIT)) < 0 ||
	    ipcbus_value_set(map, "confirm", ipcbus_value_bool(
			mode == GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)) < 0 ||
	    ipcbus_value_set(map, "label",
			ipcbus_value_string(label[0] ? _(label) : "")) < 0 ||
	    ipcbus_value_set(map, "accept",
			ipcbus_value_string(accept[0] ? _(accept) : "")) < 0 ||
	    ipcbus_value_set(map, "secondary",
			ipcbus_value_string(secondary[0] ? _(secondary) : "")) < 0 ||
	    ipcbus_value_set(map, "prompt", ipcbus_value_string(
			editor->prompt.text ? editor->prompt.text : "")) < 0 ||
	    ipcbus_value_set(map, "quit",
			ipcbus_value_bool(editor->quit_requested)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static const script_api text_editor_apis[] = {
	{ "txted.open", "s", '-', text_editor_open },
	{ "txted.close", "", 'v', text_editor_close },
	{ "txted.action", "s", '-', text_editor_action },
	{ "txted.control", "ss", '-', text_editor_control },
	{ "txted.state", "", 'v', text_editor_state },
};

static void text_editor_fini(void *opaque)
{
	struct text_editor_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
	if (state->sync_pending)
		(void)lv_async_call_cancel(text_editor_sync, state);
	text_editor_surface_release(&state->surface);
	(void)gui_text_editor_destroy(&state->editor);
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
	if (text_editor_surface_init(&state->surface, &state->editor, 0) < 0 ||
	    gui_text_editor_init(&state->editor, &state->backend, NULL) < 0) {
		free(state);
		return -1;
	}
	state->surface.changed = text_editor_changed;
	state->surface.opaque = state;
	if (host->register_widget(host->ctx, "aux_text_view",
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
