/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Thin script bridge to the shared bounded text-editor model. */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-app-host.h>
#include <gui/text-editor.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <text-editor/text-editor-private.h>
#include <unistd.h>

struct text_editor_app_state {
	struct aux_app_native_host host;
	gui_text_editor *editor;
	bool ui_ready;
	uint64_t touch_id;
};

static lv_obj_t *text_editor_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct text_editor_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || !state->ui_ready || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_set_width(box, LV_PCT(100));
	lv_obj_set_flex_grow(box, 1);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	(void)editor_surface_build(box, NULL);
	editor_surface_sync();
	return box;
}

static int text_editor_load(
	void *opaque, const char *path, char **data, size_t *length, size_t limit
)
{
	struct stat info;
	char *buffer;
	size_t used = 0;
	int fd;

	(void)opaque;
	if (!path || !data || !length || !limit) {
		errno = EINVAL;
		return -1;
	}
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return -1;
	if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode)) {
		int saved = errno ? errno : EINVAL;
		close(fd);
		errno = saved;
		return -1;
	}
	if (info.st_size < 0 || (uint64_t)info.st_size > limit) {
		close(fd);
		errno = EFBIG;
		return -1;
	}
	if (!(buffer = malloc((size_t)info.st_size + 1U))) {
		close(fd);
		return -1;
	}
	while (used < (size_t)info.st_size) {
		ssize_t got = read(fd, buffer + used,
			(size_t)info.st_size - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			int saved = got < 0 ? errno : EIO;
			free(buffer);
			close(fd);
			errno = saved;
			return -1;
		}
		used += (size_t)got;
	}
	if (close(fd) < 0) {
		int saved = errno;
		free(buffer);
		errno = saved;
		return -1;
	}
	buffer[used] = '\0';
	*data = buffer;
	*length = used;
	return 0;
}

static int text_editor_write_all(int fd, const char *data, size_t length)
{
	size_t done = 0;

	while (done < length) {
		ssize_t written = write(fd, data + done, length - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0) {
			errno = written < 0 ? errno : EIO;
			return -1;
		}
		done += (size_t)written;
	}
	return 0;
}

/* Write beside the destination and publish it with one rename. */
static int text_editor_save(
	void *opaque, const char *path, const char *data, size_t length
)
{
	char directory[GUI_TEXT_EDITOR_PATH_MAX];
	char temporary[GUI_TEXT_EDITOR_PATH_MAX * 2U];
	const char *slash;
	const char *base;
	int directory_fd = -1, temporary_fd = -1;
	int saved = 0;

	(void)opaque;
	if (!path || !path[0] || (!data && length) ||
	    strnlen(path, GUI_TEXT_EDITOR_PATH_MAX) >= GUI_TEXT_EDITOR_PATH_MAX) {
		errno = EINVAL;
		return -1;
	}
	slash = strrchr(path, '/');
	if (slash) {
		size_t directory_length = (size_t)(slash - path);
		if (!directory_length) {
			directory[0] = '/';
			directory[1] = '\0';
		} else {
			memcpy(directory, path, directory_length);
			directory[directory_length] = '\0';
		}
		base = slash + 1;
	} else {
		strcpy(directory, ".");
		base = path;
	}
	if (!base[0] || strlen(base) >= GUI_TEXT_EDITOR_PATH_MAX / 2U) {
		errno = EINVAL;
		return -1;
	}
	if ((directory_fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0)
		return -1;
	if (snprintf(temporary, sizeof(temporary), "%s/.%s.aux-tmp-XXXXXX",
		     directory, base) >= (int)sizeof(temporary)) {
		saved = ENAMETOOLONG;
		goto fail;
	}
	temporary_fd = mkstemp(temporary);
	if (temporary_fd < 0)
		goto fail;
	if (fcntl(temporary_fd, F_SETFD, FD_CLOEXEC) < 0 ||
	    text_editor_write_all(temporary_fd, data, length) < 0 ||
	    fsync(temporary_fd) < 0) {
		saved = errno;
		goto fail;
	}
	if (close(temporary_fd) < 0) {
		temporary_fd = -1;
		saved = errno;
		goto fail;
	}
	temporary_fd = -1;
	if (rename(temporary, path) < 0) {
		saved = errno;
		goto fail;
	}
	if (fsync(directory_fd) < 0) {
		saved = errno;
		goto fail;
	}
	if (close(directory_fd) < 0)
		return -1;
	return 0;
fail:
	if (temporary_fd >= 0)
		close(temporary_fd);
	(void)unlink(temporary);
	if (directory_fd >= 0)
		close(directory_fd);
	errno = saved ? saved : EIO;
	return -1;
}

static const gui_text_editor_backend_ops text_editor_backend = {
	.load = text_editor_load,
	.save = text_editor_save,
};

static struct text_editor_app_state *text_editor_state(struct script *script)
{
	return script_call_data(script);
}

static int text_editor_snapshot(
	struct text_editor_app_state *state, script_value *result
)
{
	gui_text_editor *editor;
	ipcbus_value *map;

	if (!state || !(map = ipcbus_value_map())) {
		errno = ENOMEM;
		return -1;
	}
	editor = state->editor;
	editor_surface_sync();
	if (ipcbus_value_set(map, "text", ipcbus_value_stringn(
			editor->document.text, editor->document.length)) < 0 ||
	    ipcbus_value_set(map, "path", ipcbus_value_string(editor->path)) < 0 ||
	    ipcbus_value_set(map, "status", ipcbus_value_string(editor->status)) < 0 ||
	    ipcbus_value_set(map, "status_code", ipcbus_value_int(editor->status_code)) < 0 ||
	    ipcbus_value_set(map, "dirty", ipcbus_value_bool(
			gui_text_editor_modified(editor))) < 0 ||
	    ipcbus_value_set(map, "line_count", ipcbus_value_int(editor->line_count)) < 0 ||
	    ipcbus_value_set(map, "max_columns", ipcbus_value_int(editor->max_columns)) < 0 ||
	    ipcbus_value_set(map, "mode", ipcbus_value_int(editor->mode)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static int text_editor_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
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
	handled = editor_event(&event, NULL);
	if (handled < 0)
		return -1;
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
	result->value = ipcbus_value_int(handled);
	return 0;
}

static bool text_editor_touch(
	const struct window_event *event, void *opaque
)
{
	struct text_editor_app_state *state = opaque;
	int handled;

	if (!state || !event)
		return false;
	handled = editor_event(event, NULL);
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
	return handled == AUX_LV_APP_EVENT_CONSUMED;
}

static int text_editor_open(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *path = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	if (!state || !state->editor || !path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	if (gui_text_editor_open_document(state->editor, path) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_new(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);

	(void)args;
	(void)count;
	if (!state || !state->editor || gui_text_editor_new_document(state->editor) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_set(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *text;
	size_t length;

	(void)count;
	if (!state || !state->editor ||
	    !(text = ipcbus_value_as_string(args[0].value, &length)) ||
	    text_editor_replace_range(state->editor, 0,
		state->editor->document.length, text, length, true) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_operation(
	struct script *script, script_value *args, size_t count,
	script_value *result, gui_text_editor_action action
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	int operation;

	(void)args;
	(void)count;
	if (!state)
		return -1;
	operation = gui_text_editor_dispatch(state->editor, action, NULL);
	if (operation < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_undo(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_UNDO);
}

static int text_editor_redo(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_REDO);
}

static int text_editor_copy(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_COPY);
}

static int text_editor_cut(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_CUT);
}

static int text_editor_paste(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_PASTE);
}

static int text_editor_select_all(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	return text_editor_operation(script, args, count, result,
		GUI_TEXT_EDITOR_ACTION_SELECT_ALL);
}

static int text_editor_save_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);

	(void)args;
	(void)count;
	if (!state || !state->editor || gui_text_editor_save_document(state->editor) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_save_as(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *path = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	if (!state || !state->editor || !path || !path[0] ||
	    gui_text_editor_save_document_as(state->editor, path) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_find(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *query = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	if (!state || !state->editor || !query || gui_text_editor_find(
		state->editor, query, strlen(query), true) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_find_next(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);

	(void)args;
	(void)count;
	if (!state || !state->editor || gui_text_editor_dispatch(
		state->editor, GUI_TEXT_EDITOR_ACTION_FIND_NEXT, NULL) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_replace_next(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *query = ipcbus_value_as_string(args[0].value, NULL);
	const char *replacement = ipcbus_value_as_string(args[1].value, NULL);

	(void)count;
	if (!state || !state->editor || !query || !replacement || gui_text_editor_replace_next(
		state->editor, query, strlen(query), replacement,
		strlen(replacement), true) < 0)
		return -1;
	return text_editor_snapshot(state, result);
}

static int text_editor_replace_all(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct text_editor_app_state *state = text_editor_state(script);
	const char *query = ipcbus_value_as_string(args[0].value, NULL);
	const char *replacement = ipcbus_value_as_string(args[1].value, NULL);
	size_t matches;

	(void)count;
	if (!state || !state->editor || !query || !replacement || gui_text_editor_replace_all(
		state->editor, query, strlen(query), replacement,
		strlen(replacement), &matches) < 0)
		return -1;
	if (text_editor_snapshot(state, result) < 0)
		return -1;
	return ipcbus_value_set(result->value, "matches",
		ipcbus_value_int(matches));
}

static int text_editor_snapshot_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	return text_editor_snapshot(text_editor_state(script), result);
}

static const script_api text_editor_apis[] = {
	{ "txted.snapshot", "", 'v', text_editor_snapshot_api },
	{ "txted.key", "ii", 'v', text_editor_key },
	{ "txted.open", "s", 'v', text_editor_open },
	{ "txted.new", "", 'v', text_editor_new },
	{ "txted.set", "s", 'v', text_editor_set },
	{ "txted.save", "", 'v', text_editor_save_api },
	{ "txted.save_as", "s", 'v', text_editor_save_as },
	{ "txted.undo", "", 'v', text_editor_undo },
	{ "txted.redo", "", 'v', text_editor_redo },
	{ "txted.copy", "", 'v', text_editor_copy },
	{ "txted.cut", "", 'v', text_editor_cut },
	{ "txted.paste", "", 'v', text_editor_paste },
	{ "txted.select_all", "", 'v', text_editor_select_all },
	{ "txted.find", "s", 'v', text_editor_find },
	{ "txted.find_next", "", 'v', text_editor_find_next },
	{ "txted.replace_next", "ss", 'v', text_editor_replace_next },
	{ "txted.replace_all", "ss", 'v', text_editor_replace_all },
};

static void text_editor_fini(void *opaque)
{
	struct text_editor_app_state *state = opaque;

	if (!state)
		return;
	if (state->touch_id && state->host.unwatch_touch)
		(void)state->host.unwatch_touch(state->host.ctx, state->touch_id);
	if (state->ui_ready)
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
	    !host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	if (editor_ui_init(&text_editor_backend, NULL, 0) < 0) {
		free(state);
		return -1;
	}
	state->editor = editor_model();
	state->ui_ready = true;
	if (host->register_widget(host->ctx, "aux_text_editor",
			text_editor_create_widget, state) < 0 ||
	    host->register_apis(host->ctx, text_editor_apis,
			sizeof(text_editor_apis) / sizeof(*text_editor_apis), state) < 0) {
		text_editor_fini(state);
		return -1;
	}
	if (!host->watch_touch || host->watch_touch(host->ctx,
			text_editor_touch, state, &state->touch_id) < 0) {
		text_editor_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = text_editor_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
