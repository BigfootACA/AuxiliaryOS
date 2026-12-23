/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The history of the built-in clipboard, its limits and where confd keeps it. */

#include <clipboard-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

struct clipboard_app_state {
	clipboard_history history;
	/* What names each entry while this runs; the store keeps texts only. */
	int64_t ids[CLIPBOARD_HISTORY_MAX];
	int64_t last_id;
	/* Why the stored history could not be read; 0 once it was. */
	int unread;
};

/* The index of the entry that id names. */
static int clipboard_find(
	const struct clipboard_app_state *state, int64_t id, size_t *index
)
{
	for (size_t at = 0; at < state->history.count; at++) {
		if (state->ids[at] == id) {
			*index = at;
			return 0;
		}
	}
	errno = ENOENT;
	return -1;
}

/* Entries are distinct: the id of the one that reads text, 0 without one. */
static int64_t clipboard_id_of(
	const struct clipboard_app_state *state, const char *text
)
{
	for (size_t at = 0; at < state->history.count; at++) {
		if (!strcmp(clipboard_history_at(&state->history, at), text))
			return state->ids[at];
	}
	return 0;
}

/*
 * The ids for the history that replaces the current one: the entry that reads
 * edited takes edited_id, one that was there keeps its own, others are new.
 */
static void clipboard_identify(
	struct clipboard_app_state *state, const clipboard_history *next,
	int64_t *ids, const char *edited, int64_t edited_id
)
{
	for (size_t at = 0; at < next->count; at++) {
		const char *text = clipboard_history_at(next, at);
		int64_t id = edited && !strcmp(text, edited) ?
			edited_id : clipboard_id_of(state, text);

		ids[at] = id ? id : ++state->last_id;
	}
}

static const char *clipboard_string(const script_value *arg)
{
	size_t length;
	const char *text = ipcbus_value_as_string(arg->value, &length);

	if (!text)
		errno = EINVAL;
	return text;
}

/*
 * Saves the staged history and takes it, or keeps the old one and the error.
 * A history that could not be read is not written over.
 */
static int clipboard_commit(
	struct clipboard_app_state *state, clipboard_history *staged, int result,
	const char *edited, int64_t edited_id
)
{
	int64_t ids[CLIPBOARD_HISTORY_MAX] = { 0 };
	int saved;

	if (result >= 0) {
		clipboard_identify(state, staged, ids, edited, edited_id);
		result = clipboard_history_commit(&state->history, staged,
			clipboard_store_save, &state->unread);
		if (result >= 0)
			memcpy(state->ids, ids, sizeof(ids));
	}
	saved = errno;
	clipboard_history_destroy(staged);
	errno = saved;
	return result;
}

static int clipboard_items_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct clipboard_app_state *state = script_call_data(script);

	ipcbus_value *array, *entry;

	(void)args;
	(void)count;
	if (!(array = ipcbus_value_array()))
		return -1;
	for (size_t at = 0; at < state->history.count; at++) {
		if (!(entry = ipcbus_value_map()) ||
		    ipcbus_value_set(entry, "id",
			    ipcbus_value_int(state->ids[at])) ||
		    ipcbus_value_set(entry, "text", ipcbus_value_string(
			    clipboard_history_at(&state->history, at)))) {
			ipcbus_value_free(entry);
			ipcbus_value_free(array);
			errno = ENOMEM;
			return -1;
		}
		/* The array takes the entry over, also when it cannot. */
		if (ipcbus_value_append(array, entry)) {
			ipcbus_value_free(array);
			errno = ENOMEM;
			return -1;
		}
	}
	result->value = array;
	return 0;
}

static int clipboard_reload_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct clipboard_app_state *state = script_call_data(script);
	int64_t ids[CLIPBOARD_HISTORY_MAX] = { 0 };
	clipboard_history staged;

	(void)args;
	(void)count;
	(void)result;
	state->unread = 0;
	clipboard_history_init(&staged);
	if (clipboard_store_load(&staged) < 0) {
		state->unread = errno ? errno : EIO;
		return -1;
	}
	clipboard_identify(state, &staged, ids, NULL, 0);
	clipboard_history_destroy(&state->history);
	state->history = staged;
	memcpy(state->ids, ids, sizeof(ids));
	return 0;
}

/* Adds text, or replaces the entry old names when it is not 0; gives its id. */
static int clipboard_put_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct clipboard_app_state *state = script_call_data(script);
	clipboard_history staged;
	const char *text;
	int64_t old = 0;
	size_t index;
	int put = -1;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &old)) {
		errno = EINVAL;
		return -1;
	}
	if (!(text = clipboard_string(&args[1])))
		return -1;
	clipboard_history_init(&staged);
	if (!clipboard_history_clone(&staged, &state->history)) {
		if (!old)
			put = clipboard_history_push(&staged, text, strlen(text));
		else if (!clipboard_find(state, old, &index))
			put = clipboard_history_set(
				&staged, index, text, strlen(text));
	}
	if (clipboard_commit(state, &staged, put, old ? text : NULL, old) < 0)
		return -1;
	result->value = ipcbus_value_int(clipboard_id_of(state, text));
	return result->value ? 0 : -1;
}

/* The text of the entry that id names; fails as put and remove do without one. */
static int clipboard_text_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct clipboard_app_state *state = script_call_data(script);
	int64_t id = 0;
	size_t index;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &id)) {
		errno = EINVAL;
		return -1;
	}
	if (clipboard_find(state, id, &index))
		return -1;
	result->value = ipcbus_value_string(
		clipboard_history_at(&state->history, index));
	return result->value ? 0 : -1;
}

static int clipboard_remove_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct clipboard_app_state *state = script_call_data(script);
	clipboard_history staged;
	int64_t id = 0;
	size_t index;
	int removed = -1;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &id)) {
		errno = EINVAL;
		return -1;
	}
	clipboard_history_init(&staged);
	if (!clipboard_history_clone(&staged, &state->history) &&
	    !clipboard_find(state, id, &index))
		removed = clipboard_history_remove(&staged, index);
	return clipboard_commit(state, &staged, removed, NULL, 0);
}

static int clipboard_clear_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history staged;

	(void)args;
	(void)count;
	(void)result;
	clipboard_history_init(&staged);
	return clipboard_commit(script_call_data(script), &staged, 0, NULL, 0);
}

static const script_api clipboard_apis[] = {
	{ "clip.items", "", 'v', clipboard_items_api },
	{ "clip.text", "i", 'v', clipboard_text_api },
	{ "clip.reload", "", '-', clipboard_reload_api },
	{ "clip.put", "is", 'v', clipboard_put_api },
	{ "clip.remove", "i", '-', clipboard_remove_api },
	{ "clip.clear", "", '-', clipboard_clear_api },
};

static void clipboard_fini(void *opaque)
{
	struct clipboard_app_state *state = opaque;

	clipboard_history_destroy(&state->history);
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
	    !host->register_apis || !fini_out || !opaque_out) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	clipboard_history_init(&state->history);
	if (host->register_apis(
		    host->ctx, clipboard_apis,
		    sizeof(clipboard_apis) / sizeof(*clipboard_apis), state) < 0) {
		clipboard_fini(state);
		return -1;
	}
	*fini_out = clipboard_fini;
	*opaque_out = state;
	return 0;
}
