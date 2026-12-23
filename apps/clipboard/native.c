/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The history of the built-in clipboard, its limits and where confd keeps it. */

#include <clipboard-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

/* Entries are distinct, so the text is what names one. */
static int clipboard_find(
	const clipboard_history *history, const char *text, size_t *index
)
{
	for (size_t at = 0; at < history->count; at++) {
		if (!strcmp(clipboard_history_at(history, at), text)) {
			*index = at;
			return 0;
		}
	}
	errno = ENOENT;
	return -1;
}

static const char *clipboard_string(const script_value *arg)
{
	size_t length;
	const char *text = ipcbus_value_as_string(arg->value, &length);

	if (!text)
		errno = EINVAL;
	return text;
}

/* Saves the staged history and takes it, or keeps the old one and the error. */
static int clipboard_commit(
	clipboard_history *history, clipboard_history *staged, int result
)
{
	int saved;

	if (result >= 0)
		result = clipboard_history_commit(
			history, staged, clipboard_store_save, NULL);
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
	(void)args;
	(void)count;
	result->value = clipboard_history_to_value(script_call_data(script));
	return result->value ? 0 : -1;
}

static int clipboard_reload_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history *history = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	clipboard_history_destroy(history);
	return clipboard_store_load(history);
}

/* Adds text, or replaces the entry that reads old. */
static int clipboard_put_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history *history = script_call_data(script);
	clipboard_history staged;
	const char *old, *text;
	size_t index;
	int put = -1;

	(void)count;
	(void)result;
	if (!(old = clipboard_string(&args[0])) ||
	    !(text = clipboard_string(&args[1])))
		return -1;
	clipboard_history_init(&staged);
	if (!clipboard_history_clone(&staged, history)) {
		if (!old[0])
			put = clipboard_history_push(&staged, text, strlen(text));
		else if (!clipboard_find(&staged, old, &index))
			put = clipboard_history_set(
				&staged, index, text, strlen(text));
	}
	return clipboard_commit(history, &staged, put);
}

static int clipboard_remove_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history *history = script_call_data(script);
	clipboard_history staged;
	const char *text;
	size_t index;
	int removed = -1;

	(void)count;
	(void)result;
	if (!(text = clipboard_string(&args[0])))
		return -1;
	clipboard_history_init(&staged);
	if (!clipboard_history_clone(&staged, history) &&
	    !clipboard_find(&staged, text, &index))
		removed = clipboard_history_remove(&staged, index);
	return clipboard_commit(history, &staged, removed);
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
	return clipboard_commit(script_call_data(script), &staged, 0);
}

static const script_api clipboard_apis[] = {
	{ "clip.items", "", 'v', clipboard_items_api },
	{ "clip.reload", "", '-', clipboard_reload_api },
	{ "clip.put", "ss", '-', clipboard_put_api },
	{ "clip.remove", "s", '-', clipboard_remove_api },
	{ "clip.clear", "", '-', clipboard_clear_api },
};

static void clipboard_fini(void *opaque)
{
	clipboard_history_destroy(opaque);
	free(opaque);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	clipboard_history *history;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !fini_out || !opaque_out) {
		errno = EINVAL;
		return -1;
	}
	if (!(history = calloc(1, sizeof(*history))))
		return -1;
	clipboard_history_init(history);
	if (host->register_apis(
		    host->ctx, clipboard_apis,
		    sizeof(clipboard_apis) / sizeof(*clipboard_apis), history) < 0) {
		clipboard_fini(history);
		return -1;
	}
	*fini_out = clipboard_fini;
	*opaque_out = history;
	return 0;
}
