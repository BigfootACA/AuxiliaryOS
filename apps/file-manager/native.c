/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the XML file manager.
 *
 * Directory traversal, path handling and tree operations deliberately use the
 * same POSIX backend as the built-in file manager.  The script layer only
 * owns presentation state (selection, sorting and bookmarks).
 */

#include "file-manager-private.h"
#include "listing.h"
#include "posix-tree.h"
#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <script/script.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/window.h>
#include <unistd.h>

/* The most rows the list widget takes. */
#define FM_ITEMS_MAX 1000000U
#define FM_VIEW_MAIN 0U
#define FM_VIEW_CHOOSER 1U
#define FM_VIEWS 2U
/* With this many replaced views still running, no other folder is opened. */
#define FM_RETIRED 16U

typedef struct fm_context fm_context;
typedef struct fm_view fm_view;

struct fm_view {
	file_manager_listing listing;
	uint64_t id;
	atomic_bool cancel;
	/* Set by the worker as its last touch of the view. */
	atomic_bool done;
	/* A step is submitted and its completion not yet taken. */
	bool running;
	/* The worker opened the folder, or could not. */
	bool started, unopened;
	int error;
	/* The next replaced view whose step still runs. */
	fm_view *next;
};

struct fm_context {
	file_manager_posix_context posix;
	const gui_file_manager_backend_ops *backend;
	const aux_app_native_host *host;
	char **clipboard;
	size_t clipboard_count;
	bool clipboard_move;
	atomic_bool cancel_requested;
	atomic_bool work_active;
	atomic_size_t progress_done;
	atomic_size_t progress_total;
	int progress_fd;
	uint64_t progress_watch;
	/* What is shown, and what replaces it once its first batch is good. */
	fm_view *views[FM_VIEWS];
	fm_view *pending[FM_VIEWS];
	fm_view *retired;
	uint64_t view_id;
	gui_file_manager_sort_field sort_field;
	gui_file_manager_sort_direction sort_direction;
	/* The first failure of the last operation; the worker writes it. */
	char error_path[GUI_FILE_MANAGER_PATH_MAX];
	int error_code;
	/* How the last press was made; scripts cannot tell from a click. */
	uint64_t input_watch;
	bool press_touch;
	bool press_key;
	uint8_t control;
	uint8_t shift;
};

typedef struct fm_transfer_job fm_transfer_job;

struct fm_transfer_job {
	fm_context *context;
	char **sources;
	size_t count;
	char *destination;
	bool move;
	char policy[16];
};

static fm_context fm_global;

static fm_context *fm_get_context(struct script *script)
{
	fm_context *context = script_call_data(script);

	return context ? context : &fm_global;
}

static int fm_selection_mode(const char *text,
	gui_file_manager_selection_mode *mode)
{
	if (!text || !mode)
		return -1;
	if (!strcmp(text, "replace"))
		*mode = GUI_FILE_MANAGER_SELECT_REPLACE;
	else if (!strcmp(text, "toggle"))
		*mode = GUI_FILE_MANAGER_SELECT_TOGGLE;
	else if (!strcmp(text, "range"))
		*mode = GUI_FILE_MANAGER_SELECT_RANGE;
	else
		return -1;
	return 0;
}

static const char *fm_type_name(gui_file_manager_entry_type type)
{
	switch (type) {
	case GUI_FILE_MANAGER_ENTRY_FILE:
		return "file";
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:
		return "directory";
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:
		return "symlink";
	case GUI_FILE_MANAGER_ENTRY_DEVICE:
		return "device";
	case GUI_FILE_MANAGER_ENTRY_FIFO:
		return "fifo";
	case GUI_FILE_MANAGER_ENTRY_SOCKET:
		return "socket";
	default:
		return "unknown";
	}
}

static gui_file_manager_entry_type fm_type_from_stat(const struct stat *status)
{
	if (S_ISREG(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_FILE;
	if (S_ISDIR(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_DIRECTORY;
	if (S_ISLNK(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_SYMLINK;
	if (S_ISCHR(status->st_mode) || S_ISBLK(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_DEVICE;
	if (S_ISFIFO(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_FIFO;
	if (S_ISSOCK(status->st_mode))
		return GUI_FILE_MANAGER_ENTRY_SOCKET;
	return GUI_FILE_MANAGER_ENTRY_UNKNOWN;
}

static int fm_map_set_string(ipcbus_value *map, const char *key,
	const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int fm_map_set_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int fm_map_set_bool(ipcbus_value *map, const char *key, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static ipcbus_value *fm_entry_value(const gui_file_manager_entry *entry,
	const char *directory)
{
	ipcbus_value *map;
	char path[GUI_FILE_MANAGER_PATH_MAX];
	char details[64];
	int64_t size;

	if (gui_file_manager_path_join(directory, entry->name, path,
				       sizeof(path)) < 0)
		return NULL;
	map = ipcbus_value_map();
	if (!map)
		return NULL;
	size = entry->size > INT64_MAX ? INT64_MAX : (int64_t)entry->size;
	if (fm_map_set_string(map, "name", entry->name) < 0 ||
	    fm_map_set_string(map, "path", path) < 0 ||
	    fm_map_set_string(map, "type", fm_type_name(entry->type)) < 0 ||
	    fm_map_set_string(map, "icon",
			      gui_file_manager_entry_icon(entry)) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	gui_file_manager_entry_details(entry, details, sizeof(details));
	if (fm_map_set_string(map, "detail", details) < 0 ||
    fm_map_set_bool(map, "dir",
		    entry->type == GUI_FILE_MANAGER_ENTRY_DIRECTORY) < 0 ||
    fm_map_set_bool(map, "symlink",
		    entry->type == GUI_FILE_MANAGER_ENTRY_SYMLINK) < 0 ||
	    fm_map_set_int(map, "size", size) < 0 ||
	    fm_map_set_int(map, "modified", entry->modified) < 0 ||
	    fm_map_set_int(map, "mode", (int64_t)entry->mode) < 0 ||
	    fm_map_set_int(map, "inode",
			   entry->inode > INT64_MAX ? INT64_MAX :
			   (int64_t)entry->inode) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

/*
 * A view is one listing shown: the directory or search in the window, and the
 * folder chooser. It is read and sorted a batch at a time as host work, and
 * each completion publishes what there is and asks for the next batch, so
 * nothing runs or waits between them.
 */
static bool fm_view_cancelled(void *opaque)
{
	fm_view *view = opaque;

	return atomic_load(&view->cancel);
}

static int fm_view_work(void *opaque, char **result, size_t *length)
{
	fm_view *view = opaque;
	char text[24];
	int error = 0;

	/* Opening may wait for the filesystem, so it is done here too. */
	if (!view->started && !view->unopened) {
		if (file_manager_listing_start(&view->listing) < 0) {
			error = errno ? errno : EIO;
			view->unopened = true;
			view->listing.finished = true;
		} else {
			view->started = true;
		}
	}
	if (view->started &&
	    file_manager_listing_step(&view->listing, fm_view_cancelled, view) < 0)
		error = errno ? errno : EIO;
	view->error = error == ECANCELED ? 0 : error;
	/* The view is named by its number, which outlives its memory. */
	snprintf(text, sizeof(text), "%llu", (unsigned long long)view->id);
	atomic_store(&view->done, true);
	if (!(*result = strdup(text)))
		return ENOMEM;
	*length = strlen(text);
	return 0;
}

static void fm_view_free(fm_view *view)
{
	if (!view)
		return;
	file_manager_listing_release(&view->listing);
	free(view);
}

static bool fm_view_idle(fm_view *view)
{
	return !view->running || atomic_load(&view->done);
}

/*
 * Also reclaims a view whose completion never reached the script. Returns how
 * many still run.
 */
static size_t fm_view_reclaim(fm_context *context)
{
	fm_view **link = &context->retired, *view;
	size_t running = 0;

	while ((view = *link)) {
		if (fm_view_idle(view)) {
			*link = view->next;
			fm_view_free(view);
		} else {
			link = &view->next;
			running++;
		}
	}
	return running;
}

/* Drop a view; one with a step still running is freed once that is over. */
static void fm_view_retire(fm_context *context, fm_view **slot)
{
	fm_view *view = *slot;

	if (!view)
		return;
	*slot = NULL;
	atomic_store(&view->cancel, true);
	if (fm_view_idle(view)) {
		fm_view_free(view);
		return;
	}
	view->next = context->retired;
	context->retired = view;
}

/* The chooser lists folders by name; the window follows its sort header. */
static gui_file_manager_sort_field fm_view_field(const fm_context *context,
	size_t slot)
{
	return slot == FM_VIEW_MAIN ? context->sort_field :
		GUI_FILE_MANAGER_SORT_NAME;
}

static gui_file_manager_sort_direction fm_view_direction(
	const fm_context *context, size_t slot)
{
	return slot == FM_VIEW_MAIN ? context->sort_direction :
		GUI_FILE_MANAGER_SORT_ASCENDING;
}

static int fm_view_start(fm_context *context, size_t slot, fm_view *view)
{
	uint64_t work = 0;

	if (!view || view->running)
		return 0;
	if (!context->host || !context->host->submit_work) {
		errno = ENOSYS;
		return -1;
	}
	file_manager_listing_order(&view->listing, fm_view_field(context, slot),
				   fm_view_direction(context, slot));
	atomic_store(&view->cancel, false);
	atomic_store(&view->done, false);
	view->error = 0;
	view->running = true;
	if (context->host->submit_work(context->host->ctx, fm_view_work, view,
				       "fm.view_step", &work) < 0) {
		view->running = false;
		return -1;
	}
	return 0;
}

/*
 * Open what is to replace a slot's view. Neither opening nor reading the folder
 * happens on this thread. The shown view stays until fm_view_take() has a good
 * first batch; on any failure it stays for good.
 */
static int fm_view_open(fm_context *context, size_t slot, const char *path,
	const char *query, unsigned flags, bool keep, script_value *result)
{
	char normalized[GUI_FILE_MANAGER_PATH_MAX];
	fm_view *view;
	int saved;

	if (!path || gui_file_manager_path_normalize(path, normalized,
						     sizeof(normalized)) < 0)
		return -1;
	/* Folders that hang keep their views; do not pile up more. */
	if (fm_view_reclaim(context) >= FM_RETIRED) {
		errno = EBUSY;
		return -1;
	}
	if (!(view = calloc(1, sizeof(*view))))
		return -1;
	view->id = ++context->view_id;
	atomic_init(&view->cancel, false);
	atomic_init(&view->done, false);
	file_manager_listing_init(&view->listing);
	if (file_manager_listing_prepare(&view->listing, context->backend, normalized,
					 query, flags, FM_ITEMS_MAX) < 0 ||
	    (keep && context->views[slot] &&
	     file_manager_listing_keep(&view->listing,
				       &context->views[slot]->listing) < 0) ||
	    fm_view_start(context, slot, view) < 0) {
		saved = errno;
		fm_view_free(view);
		errno = saved;
		return -1;
	}
	/* The latest request wins. */
	fm_view_retire(context, &context->pending[slot]);
	context->pending[slot] = view;
	result->value = ipcbus_value_int((int64_t)view->id);
	return result->value ? 0 : -1;
}

static file_manager_listing *fm_listing(fm_context *context, size_t slot)
{
	return context->views[slot] ? &context->views[slot]->listing : NULL;
}

static int fm_load(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	bool hidden, keep;

	(void)count;
	if (!ipcbus_value_as_bool(args[1].value, &hidden) ||
	    !ipcbus_value_as_bool(args[2].value, &keep)) {
		errno = EINVAL;
		return -1;
	}
	return fm_view_open(fm_get_context(script), FM_VIEW_MAIN,
			    ipcbus_value_as_string(args[0].value, NULL), NULL,
			    hidden ? FILE_MANAGER_LISTING_HIDDEN : 0U, keep, result);
}

static int fm_search_start(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	const char *query = ipcbus_value_as_string(args[1].value, NULL);

	(void)count;
	if (!query || !query[0]) {
		errno = EINVAL;
		return -1;
	}
	return fm_view_open(fm_get_context(script), FM_VIEW_MAIN,
			    ipcbus_value_as_string(args[0].value, NULL), query,
			    FILE_MANAGER_LISTING_HIDDEN, false, result);
}

static int fm_choose(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	(void)count;
	return fm_view_open(fm_get_context(script), FM_VIEW_CHOOSER,
			    ipcbus_value_as_string(args[0].value, NULL), NULL,
			    FILE_MANAGER_LISTING_HIDDEN |
			    FILE_MANAGER_LISTING_DIRECTORIES, false, result);
}

static int fm_choose_close(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	(void)result;
	fm_view_retire(context, &context->pending[FM_VIEW_CHOOSER]);
	fm_view_retire(context, &context->views[FM_VIEW_CHOOSER]);
	return 0;
}

static bool fm_view_finished(const fm_view *view, int64_t id)
{
	return view && view->id == (uint64_t)id && view->running &&
		atomic_load(&view->done);
}

/*
 * Publishes a finished batch. Null for a view that was replaced; failed for one
 * that was to replace the shown view and is dropped instead.
 */
static int fm_view_take(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	fm_view *view = NULL;
	ipcbus_value *map;
	size_t slot, unreadable;
	bool truncated, opening = false, failed = false;
	int64_t id;
	int error;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &id)) {
		errno = EINVAL;
		return -1;
	}
	fm_view_reclaim(context);
	for (slot = 0; slot < FM_VIEWS; slot++) {
		view = context->pending[slot];
		if ((opening = fm_view_finished(view, id)))
			break;
		view = context->views[slot];
		if (fm_view_finished(view, id))
			break;
	}
	if (slot == FM_VIEWS) {
		result->value = ipcbus_value_null();
		return result->value ? 0 : -1;
	}
	view->running = false;
	/* Stopped: what has been shown stays, and no more is read. */
	if (atomic_load(&view->cancel))
		view->listing.finished = true;
	file_manager_listing_publish(&view->listing);
	/* Read before the next step owns them. */
	unreadable = view->listing.unreadable;
	truncated = view->listing.truncated;
	error = view->error;
	if (opening) {
		failed = view->unopened || error;
		if (!failed) {
			fm_view_retire(context, &context->views[slot]);
			context->views[slot] = view;
			context->pending[slot] = NULL;
		}
	}
	if (!error && file_manager_listing_pending(&view->listing,
			fm_view_field(context, slot),
			fm_view_direction(context, slot)) &&
	    fm_view_start(context, slot, view) < 0)
		error = errno;
	if (!(map = ipcbus_value_map()) ||
	    fm_map_set_int(map, "view", (int64_t)slot) < 0 ||
	    fm_map_set_int(map, "count", (int64_t)view->listing.count) < 0 ||
	    fm_map_set_bool(map, "loading", view->running) < 0 ||
	    fm_map_set_string(map, "error", error ? strerror(error) : "") < 0 ||
	    fm_map_set_int(map, "unreadable", (int64_t)unreadable) < 0 ||
	    fm_map_set_bool(map, "truncated", truncated) < 0 ||
	    fm_map_set_bool(map, "failed", failed) < 0) {
		ipcbus_value_free(map);
		map = NULL;
	}
	if (failed)
		fm_view_retire(context, &context->pending[slot]);
	if (!map)
		return -1;
	result->value = map;
	return 0;
}

static int fm_view_cancel(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	fm_view *view = context->pending[FM_VIEW_MAIN] ?
		context->pending[FM_VIEW_MAIN] : context->views[FM_VIEW_MAIN];

	(void)args;
	(void)count;
	(void)result;
	if (view)
		atomic_store(&view->cancel, true);
	return 0;
}

static int fm_selected_count_value(fm_context *context, script_value *result)
{
	const file_manager_listing *listing = fm_listing(context, FM_VIEW_MAIN);

	result->value = ipcbus_value_int(
		listing ? (int64_t)listing->selected_count : 0);
	return result->value ? 0 : -1;
}

static int fm_sort(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	static const char *const fields[] = {"name", "size", "type", "modified"};
	static const gui_file_manager_sort_field values[] = {
		GUI_FILE_MANAGER_SORT_NAME, GUI_FILE_MANAGER_SORT_SIZE,
		GUI_FILE_MANAGER_SORT_TYPE, GUI_FILE_MANAGER_SORT_MODIFIED,
	};
	fm_context *context = fm_get_context(script);
	const char *field = ipcbus_value_as_string(args[0].value, NULL);
	bool descending;

	(void)count;
	if (field && ipcbus_value_as_bool(args[1].value, &descending)) {
		for (size_t index = 0; index < sizeof(fields) / sizeof(*fields); index++) {
			if (strcmp(field, fields[index]))
				continue;
			context->sort_field = values[index];
			context->sort_direction = descending ?
				GUI_FILE_MANAGER_SORT_DESCENDING :
				GUI_FILE_MANAGER_SORT_ASCENDING;
			/* A running step is followed by one in the new order. */
			fm_view *view = context->views[FM_VIEW_MAIN];

			if (view && !view->running &&
			    file_manager_listing_pending(&view->listing,
					context->sort_field, context->sort_direction) &&
			    fm_view_start(context, FM_VIEW_MAIN, view) < 0)
				return -1;
			result->value = ipcbus_value_bool(view && view->running);
			return result->value ? 0 : -1;
		}
	}
	errno = EINVAL;
	return -1;
}

static int fm_item(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const file_manager_item *item;
	ipcbus_value *map;
	int64_t slot, index;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &slot) || slot < 0 ||
	    slot >= FM_VIEWS ||
	    !ipcbus_value_as_int(args[1].value, &index) || index < 0 ||
	    !(item = file_manager_listing_at(fm_listing(context, (size_t)slot),
					     (size_t)index))) {
		errno = ERANGE;
		return -1;
	}
	if (!(map = fm_entry_value(&item->entry, item->directory)))
		return -1;
	if (fm_map_set_bool(map, "selected", item->entry.selected) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

/*
 * A list key names entries, not rows: the view and, for each entry of the row,
 * its place in that view's store, which holds its directory and name. Sorting
 * and arriving batches leave it alone; another view has other keys.
 */
static int fm_key(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const file_manager_listing *listing;
	int64_t slot, first, entries;
	char key[256];
	int length;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &slot) || slot < 0 ||
	    slot >= FM_VIEWS ||
	    !ipcbus_value_as_int(args[1].value, &first) || first < 0 ||
	    !ipcbus_value_as_int(args[2].value, &entries) || entries < 1 ||
	    !(listing = fm_listing(context, (size_t)slot)) ||
	    (uint64_t)first >= listing->count) {
		errno = ERANGE;
		return -1;
	}
	length = snprintf(key, sizeof(key), "%llu",
			  (unsigned long long)context->views[slot]->id);
	for (int64_t at = 0; at < entries &&
	     (uint64_t)(first + at) < listing->count; at++) {
		length += snprintf(key + length, sizeof(key) - (size_t)length,
				   ".%u", (unsigned)listing->order[first + at]);
		if ((size_t)length >= sizeof(key)) {
			errno = EOVERFLOW;
			return -1;
		}
	}
	result->value = ipcbus_value_string(key);
	return result->value ? 0 : -1;
}

/* Where the entry in a key's column is now, or -1 when it is not shown. */
static int fm_locate(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const file_manager_listing *listing;
	const char *key;
	char *end;
	int64_t slot, column;
	unsigned long long id = 0;
	ssize_t position = -1;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &slot) || slot < 0 ||
	    slot >= FM_VIEWS ||
	    !(key = ipcbus_value_as_string(args[1].value, NULL)) ||
	    !ipcbus_value_as_int(args[2].value, &column) || column < 0) {
		errno = EINVAL;
		return -1;
	}
	listing = fm_listing(context, (size_t)slot);
	if (listing &&
	    strtoull(key, &end, 10) == context->views[slot]->id) {
		int64_t at = -1;

		while (*end == '.' && at < column) {
			id = strtoull(end + 1, &end, 10);
			at++;
		}
		for (size_t index = 0; at == column && index < listing->count; index++)
			if (listing->order[index] == id) {
				position = (ssize_t)index;
				break;
			}
	}
	result->value = ipcbus_value_int(position);
	return result->value ? 0 : -1;
}

static int fm_find(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)count;
	result->value = ipcbus_value_int(file_manager_listing_find(
		fm_listing(context, FM_VIEW_MAIN),
		ipcbus_value_as_string(args[0].value, NULL)));
	return result->value ? 0 : -1;
}

/* Where the keyboard is: a row, or -1. */
static int fm_cursor(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	result->value = ipcbus_value_int(
		file_manager_listing_cursor(fm_listing(context, FM_VIEW_MAIN)));
	return result->value ? 0 : -1;
}

static int fm_selected(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const file_manager_listing *listing = fm_listing(context, FM_VIEW_MAIN);
	ipcbus_value *paths = ipcbus_value_array();

	(void)args;
	(void)count;
	if (!paths)
		return -1;
	for (size_t index = 0; listing && index < listing->count; index++) {
		char path[GUI_FILE_MANAGER_PATH_MAX];

		if (!file_manager_listing_at(listing, index)->entry.selected)
			continue;
		if (file_manager_listing_path(listing, index, path,
					      sizeof(path)) < 0 ||
		    ipcbus_value_append(paths, ipcbus_value_string(path)) < 0) {
			ipcbus_value_free(paths);
			return -1;
		}
	}
	result->value = paths;
	return 0;
}

static int fm_selected_count(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	(void)args;
	(void)count;
	return fm_selected_count_value(fm_get_context(script), result);
}

static int fm_select(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	gui_file_manager_selection_mode mode;
	int64_t index;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &index) || index < 0 ||
	    fm_selection_mode(ipcbus_value_as_string(args[1].value, NULL),
			      &mode) < 0) {
		errno = EINVAL;
		return -1;
	}
	if (file_manager_listing_select(fm_listing(context, FM_VIEW_MAIN),
					(size_t)index, mode) < 0)
		return -1;
	return fm_selected_count_value(context, result);
}

static int fm_select_all(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	if (context->views[FM_VIEW_MAIN] &&
	    file_manager_listing_select_all(fm_listing(context, FM_VIEW_MAIN)) < 0)
		return -1;
	return fm_selected_count_value(context, result);
}

static int fm_select_none(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	file_manager_listing_select_none(fm_listing(context, FM_VIEW_MAIN));
	return fm_selected_count_value(context, result);
}

static int fm_stat_value(const char *path, ipcbus_value **out)
{
	struct stat status;
	char normalized[GUI_FILE_MANAGER_PATH_MAX];
	ipcbus_value *map;
	char target[GUI_FILE_MANAGER_PATH_MAX];
	ssize_t length;
	gui_file_manager_entry_type type;

	if (gui_file_manager_path_normalize(path, normalized, sizeof(normalized)) < 0)
		return -1;
	if (lstat(normalized, &status) < 0)
		return -1;
	type = fm_type_from_stat(&status);
	map = ipcbus_value_map();
	if (!map)
		return -1;
	if (fm_map_set_string(map, "path", normalized) < 0 ||
	    fm_map_set_string(map, "type", fm_type_name(type)) < 0 ||
	    fm_map_set_bool(map, "dir", S_ISDIR(status.st_mode)) < 0 ||
	    fm_map_set_bool(map, "symlink", S_ISLNK(status.st_mode)) < 0 ||
	    fm_map_set_int(map, "size", status.st_size > INT64_MAX ? INT64_MAX :
			   (int64_t)status.st_size) < 0 ||
	    fm_map_set_int(map, "modified", status.st_mtime) < 0 ||
	    fm_map_set_int(map, "mode", (int64_t)status.st_mode) < 0 ||
	    fm_map_set_int(map, "inode", status.st_ino > INT64_MAX ? INT64_MAX :
			   (int64_t)status.st_ino) < 0)
		goto fail;
	if (S_ISLNK(status.st_mode)) {
		length = readlink(normalized, target, sizeof(target) - 1U);
		if (length < 0)
			goto fail;
		target[length] = '\0';
		if (fm_map_set_string(map, "target", target) < 0)
			goto fail;
	}
	*out = map;
	return 0;
fail:
	ipcbus_value_free(map);
	return -1;
}

static int fm_stat(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	ipcbus_value *map = NULL;
	const char *path;

	(void)script;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || fm_stat_value(path, &map) < 0)
		return -1;
	result->value = map;
	return 0;
}

static int fm_mkdir(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *path;

	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	return context->backend->make_directory(NULL, path);
}

static int fm_remove(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *path;
	ipcbus_value *info = NULL;
	const char *type;
	gui_file_manager_entry_type entry_type;

	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || fm_stat_value(path, &info) < 0)
		return -1;
	type = ipcbus_value_as_string(ipcbus_value_get(info, "type"), NULL);
	entry_type = GUI_FILE_MANAGER_ENTRY_FILE;
	if (type && !strcmp(type, "directory"))
		entry_type = GUI_FILE_MANAGER_ENTRY_DIRECTORY;
	else if (type && !strcmp(type, "symlink"))
		entry_type = GUI_FILE_MANAGER_ENTRY_SYMLINK;
	ipcbus_value_free(info);
	return context->backend->remove_path(NULL, path, entry_type);
}

static int fm_rename(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *source, *destination;
	struct stat source_status;
	char normalized_source[GUI_FILE_MANAGER_PATH_MAX];
	char normalized_destination[GUI_FILE_MANAGER_PATH_MAX];

	(void)script;
	(void)count;
	(void)result;
	source = ipcbus_value_as_string(args[0].value, NULL);
	destination = ipcbus_value_as_string(args[1].value, NULL);
	if (!source || !destination || !source[0] || !destination[0]) {
		errno = EINVAL;
		return -1;
	}
	if (gui_file_manager_path_normalize(source, normalized_source,
					   sizeof(normalized_source)) < 0 ||
	    gui_file_manager_path_normalize(destination, normalized_destination,
					   sizeof(normalized_destination)) < 0 ||
	    lstat(normalized_source, &source_status) < 0)
		return -1;
	if (!strcmp(normalized_source, normalized_destination)) {
		errno = EINVAL;
		return -1;
	}
	/* A target made by someone else meanwhile must not be replaced. */
	return renameat2(AT_FDCWD, normalized_source, AT_FDCWD,
			 normalized_destination, RENAME_NOREPLACE);
}

static void fm_error_clear(fm_context *context)
{
	context->error_path[0] = '\0';
	context->error_code = 0;
}

static void fm_error_note(fm_context *context, const char *path, int error)
{
	if (context->error_code)
		return;
	context->error_code = error ? error : EIO;
	(void)strlcpy(context->error_path, path ? path : "",
		      sizeof(context->error_path));
}

static int fm_result_new(ipcbus_value **out)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map || fm_map_set_bool(map, "ok", true) < 0 ||
	    fm_map_set_int(map, "completed", 0) < 0 ||
	    fm_map_set_int(map, "failed", 0) < 0 ||
	    fm_map_set_int(map, "skipped", 0) < 0 ||
	    fm_map_set_int(map, "cancelled", 0) < 0 ||
	    fm_map_set_int(map, "bytes_total", 0) < 0 ||
	    fm_map_set_int(map, "bytes_done", 0) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	if (ipcbus_value_set(map, "completed_paths", ipcbus_value_array()) < 0 ||
	    ipcbus_value_set(map, "failed_paths", ipcbus_value_array()) < 0 ||
	    ipcbus_value_set(map, "skipped_paths", ipcbus_value_array()) < 0 ||
	    ipcbus_value_set(map, "conflicts", ipcbus_value_array()) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	*out = map;
	return 0;
}

static int fm_result_path(ipcbus_value *result, const char *key,
	const char *path)
{
	ipcbus_value *array = ipcbus_value_get(result, key);
	ipcbus_value *item = ipcbus_value_string(path ? path : "");

	if (!array || !item) {
		ipcbus_value_free(item);
		return -1;
	}
	if (ipcbus_value_append(array, item) < 0)
		return -1;
	return 0;
}

static void fm_result_mark(ipcbus_value *result, const char *counter,
	const char *path, bool success)
{
	ipcbus_value *value;
	int64_t count = 0;

	value = ipcbus_value_get(result, counter);
	(void)ipcbus_value_as_int(value, &count);
	(void)fm_map_set_int(result, counter, count + 1);
	(void)fm_result_path(result, success ? "completed_paths" : "failed_paths",
			     path);
	if (!success)
		(void)fm_map_set_bool(result, "ok", false);
}

static bool fm_path_descendant(const char *path, const char *directory)
{
	size_t length = strlen(directory);

	return !strncmp(path, directory, length) && path[length] == '/';
}

static int fm_progress_write(fm_context *context, size_t done, size_t total)
{
	uint64_t signal = 1;
	ssize_t written;

	if (!context)
		return 0;
	atomic_store(&context->progress_done, done);
	atomic_store(&context->progress_total, total);
	if (context->progress_fd < 0)
		return 0;
	do
		written = write(context->progress_fd, &signal, sizeof(signal));
	while (written < 0 && errno == EINTR);
	if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return 0;
	if (written < 0)
		return -1;
	return 0;
}

static void fm_progress_close(fm_context *context)
{
	if (!context)
		return;
	if (context->progress_watch && context->host && context->host->unwatch_fd)
		(void)context->host->unwatch_fd(context->host->ctx,
						context->progress_watch);
	context->progress_watch = 0;
	if (context->progress_fd >= 0)
		close(context->progress_fd);
	context->progress_fd = -1;
}

static bool fm_transfer_cancelled(void *opaque)
{
	fm_context *context = opaque;

	return context && atomic_load(&context->cancel_requested);
}

/*
 * Writes out the filesystem that holds target, and says whether that worked. Its
 * directory is opened for it: target itself may be a link.
 */
static int fm_sync_target(const char *target)
{
	char *directory = strdup(target);
	char *slash = directory ? strrchr(directory, '/') : NULL;
	int fd = -1, result = -1, error;

	if (slash) {
		slash[slash == directory] = 0;
		fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	} else if (directory) {
		errno = EINVAL;
	}
	if (fd >= 0)
		result = syscall(SYS_syncfs, fd) < 0 ? -1 : 0;
	error = errno;
	if (fd >= 0)
		close(fd);
	free(directory);
	errno = error;
	return result;
}

static int fm_copy_path(fm_context *context, const char *source,
	const char *destination, gui_file_manager_entry_type type)
{
	if (context && context->backend == gui_file_manager_posix_backend())
		return file_manager_posix_tree_copy_cancelable(
			source, destination, fm_transfer_cancelled, context
		);
	return context->backend->copy_path(NULL, source, destination, type);
}

static int fm_unique_target(const char *target, char *output, size_t size)
{
	char original[GUI_FILE_MANAGER_PATH_MAX];
	const char *slash;
	char directory[GUI_FILE_MANAGER_PATH_MAX];
	struct stat status;
	unsigned index;

	if (strlcpy(original, target, sizeof(original)) >= sizeof(original)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	target = original;
	slash = strrchr(target, '/');
	if (!slash) {
		for (index = 1; index < UINT_MAX; index++) {
			int written = snprintf(output, size, "%s (%u)", target, index);

			if (written < 0 || (size_t)written >= size) {
				errno = ENAMETOOLONG;
				return -1;
			}
			if (access(output, F_OK) < 0 && errno == ENOENT)
				return 0;
		}
		errno = EEXIST;
		return -1;
	}
	if (slash == target) {
		directory[0] = '\0';
	} else {
		size_t length = (size_t)(slash - target);
		if (length >= sizeof(directory)) {
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(directory, target, length);
		directory[length] = '\0';
	}
	for (index = 1; index < UINT_MAX; index++) {
		int written;

		if (slash == target)
			written = snprintf(output, size, "/%s (%u)", slash + 1, index);
		else
			written = snprintf(output, size, "%s/%s (%u)", directory,
					  slash + 1, index);
		if (written < 0 || (size_t)written >= size) {
			errno = ENAMETOOLONG;
			return -1;
		}
		if (lstat(output, &status) < 0) {
			if (errno == ENOENT)
				return 0;
			return -1;
		}
	}
	errno = EEXIST;
	return -1;
}

static bool fm_same_object(const struct stat *source, const struct stat *target)
{
	return source && target && source->st_dev == target->st_dev &&
		source->st_ino == target->st_ino;
}

/* By identity, so another name for the source directory does not hide it. */
static int fm_directory_inside(const char *directory, const struct stat *source)
{
	struct stat status, parent_status;
	int fd, up, result = -1, saved;

	if ((fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0)
		return -1;
	while (!fstat(fd, &status)) {
		if (fm_same_object(source, &status)) {
			result = 1;
			break;
		}
		up = openat(fd, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (up < 0)
			break;
		close(fd);
		fd = up;
		if (fstat(fd, &parent_status) < 0)
			break;
		if (fm_same_object(&status, &parent_status)) {
			result = 0;
			break;
		}
	}
	saved = errno;
	close(fd);
	errno = saved;
	return result;
}

/* Two sources of one batch with the same name collide like an existing target. */
static bool fm_name_repeated(const ipcbus_value *sources, size_t index,
	const char *name)
{
	for (size_t before = 0; before < index; before++) {
		const char *source = ipcbus_value_as_string(
			ipcbus_value_at(sources, before), NULL);
		const char *other = source ? strrchr(source, '/') : NULL;

		if (other && !strcmp(other + 1, name))
			return true;
	}
	return false;
}

static int fm_transfer_with_policy(fm_context *context,
	const ipcbus_value *sources, const char *destination, bool move,
	const char *policy, ipcbus_value **out)
{
	ipcbus_value *result = NULL;
	char directory[GUI_FILE_MANAGER_PATH_MAX];
	size_t count, processed = 0;

	if (!sources || ipcbus_value_type(sources) != IPCBUS_TYPE_ARRAY ||
	    !destination || !destination[0] || !policy ||
	    (strcmp(policy, "ask") && strcmp(policy, "replace") &&
	     strcmp(policy, "skip") && strcmp(policy, "rename") &&
	     strcmp(policy, "cancel")) ||
	    gui_file_manager_path_normalize(destination, directory,
					    sizeof(directory)) < 0)
		return -1;
	{
		struct stat status;
		if (stat(directory, &status) < 0)
			return -1;
		if (!S_ISDIR(status.st_mode)) {
			errno = ENOTDIR;
			return -1;
		}
	}
	if (fm_result_new(&result) < 0)
		return -1;
	count = ipcbus_value_count(sources);
	/* Reject unsafe source/target pairs before touching any source. */
	for (size_t index = 0; index < count; index++) {
		const char *source = ipcbus_value_as_string(
			ipcbus_value_at(sources, index), NULL);
		char normalized[GUI_FILE_MANAGER_PATH_MAX];
		char target[GUI_FILE_MANAGER_PATH_MAX];
		const char *name;
		struct stat source_status, target_status;

		if (!source || gui_file_manager_path_normalize(
			source, normalized, sizeof(normalized)) < 0 ||
			lstat(normalized, &source_status) < 0)
			goto unsafe;
		name = strrchr(normalized, '/');
		if (!name || gui_file_manager_path_join(directory, name + 1, target,
					       sizeof(target)) < 0)
			goto unsafe;
		if (S_ISDIR(source_status.st_mode)) {
			int inside = fm_directory_inside(directory, &source_status);

			if (inside < 0)
				goto unsafe;
			if (inside || fm_path_descendant(target, normalized)) {
				errno = EINVAL;
				goto unsafe;
			}
		}
		if (!lstat(target, &target_status)) {
			if (fm_same_object(&source_status, &target_status)) {
				errno = EINVAL;
				goto unsafe;
			}
		} else if (errno != ENOENT) {
			goto unsafe;
		}
		continue;
unsafe:
		fm_error_note(context, source, errno);
		goto fail;
	}
	if (!strcmp(policy, "ask")) {
		for (size_t index = 0; index < count; index++) {
			const char *source = ipcbus_value_as_string(
				ipcbus_value_at(sources, index), NULL);
			char normalized[GUI_FILE_MANAGER_PATH_MAX];
			char target[GUI_FILE_MANAGER_PATH_MAX];
			struct stat source_status, target_status;
			const char *name;

			if (!source || gui_file_manager_path_normalize(
				source, normalized, sizeof(normalized)) < 0 ||
				lstat(normalized, &source_status) < 0 ||
				!(name = strrchr(normalized, '/')) ||
				gui_file_manager_path_join(directory, name + 1, target,
					sizeof(target)) < 0)
				continue;
			if (!lstat(target, &target_status) ||
			    fm_name_repeated(sources, index, name + 1)) {
				ipcbus_value *conflict = ipcbus_value_map();
				if (!conflict || fm_map_set_string(conflict, "source",
								 normalized) < 0 ||
				    fm_map_set_string(conflict, "target", target) < 0 ||
				    ipcbus_value_append(ipcbus_value_get(result, "conflicts"),
							      conflict) < 0) {
					ipcbus_value_free(conflict);
					goto fail;
				}
			}
		}
		if (ipcbus_value_count(ipcbus_value_get(result, "conflicts"))) {
			(void)fm_map_set_bool(result, "ok", false);
			*out = result;
			return 0;
		}
	}
	for (size_t index = 0; index < count; index++) {
		const char *source = ipcbus_value_as_string(
			ipcbus_value_at(sources, index), NULL);
		char normalized[GUI_FILE_MANAGER_PATH_MAX];
		char target[GUI_FILE_MANAGER_PATH_MAX];
		const char *name;
		struct stat source_status, target_status;
		gui_file_manager_entry_type source_type;

		if (!source || gui_file_manager_path_normalize(source, normalized,
						       sizeof(normalized)) < 0 ||
		    lstat(normalized, &source_status) < 0) {
			fm_error_note(context, source, errno);
			fm_result_mark(result, "failed", source ? source : "", false);
			(void)fm_progress_write(context, ++processed, count);
			continue;
		}
		source_type = fm_type_from_stat(&source_status);
		name = strrchr(normalized, '/');
		name = name ? name + 1 : normalized;
		if (gui_file_manager_path_join(directory, name, target,
					       sizeof(target)) < 0)
			goto fail;
		if (S_ISDIR(source_status.st_mode) &&
		    fm_path_descendant(target, normalized)) {
			fm_error_note(context, normalized, EINVAL);
			fm_result_mark(result, "failed", normalized, false);
			(void)fm_progress_write(context, ++processed, count);
			continue;
		}
		if (!lstat(target, &target_status)) {
			/*
			 * Under "ask" the target appeared after the check: asking
			 * again would repeat what the batch has already done.
			 */
			if (fm_same_object(&source_status, &target_status) ||
			    !strcmp(policy, "ask")) {
				fm_error_note(context, target, EEXIST);
				fm_result_mark(result, "failed", normalized, false);
				(void)fm_progress_write(context, ++processed, count);
				continue;
			}
			if (!strcmp(policy, "skip")) {
				(void)fm_result_path(result, "skipped_paths", normalized);
				(void)fm_map_set_int(result, "skipped",
							ipcbus_value_count(ipcbus_value_get(
								result, "skipped_paths")));
				(void)fm_progress_write(context, ++processed, count);
				continue;
			}
			if (!strcmp(policy, "cancel")) {
				(void)fm_map_set_bool(result, "ok", false);
				(void)fm_map_set_int(result, "cancelled", 1);
				break;
			}
			if (!strcmp(policy, "rename")) {
				if (fm_unique_target(target, target, sizeof(target)) < 0)
					goto fail;
			} else if (!strcmp(policy, "replace")) {
				fm_error_note(context, target, EEXIST);
				fm_result_mark(result, "failed", normalized, false);
				(void)fm_progress_write(context, ++processed, count);
				continue;
			}
		}
		if (atomic_load(&context->cancel_requested)) {
			(void)fm_map_set_bool(result, "ok", false);
			(void)fm_map_set_int(result, "cancelled", 1);
			break;
		}
		if (move) {
			/* EINVAL: the filesystem cannot rename without replacing. */
			if (!renameat2(AT_FDCWD, normalized, AT_FDCWD, target,
				       RENAME_NOREPLACE))
				goto complete;
			if (errno != EXDEV && errno != EINVAL)
				goto failed;
			if (fm_copy_path(context, normalized, target, source_type) < 0) {
				if (errno == ECANCELED) {
					(void)fm_map_set_bool(result, "ok", false);
					(void)fm_map_set_int(result, "cancelled", 1);
					(void)fm_progress_write(context, ++processed, count);
					break;
				}
				goto failed;
			}
			if (atomic_load(&context->cancel_requested)) {
				(void)context->backend->remove_path(NULL, target, source_type);
				(void)fm_map_set_bool(result, "ok", false);
				(void)fm_map_set_int(result, "cancelled", 1);
				(void)fm_progress_write(context, ++processed, count);
				break;
			}
			/* The copy reaches the disk before the source goes. */
			if (fm_sync_target(target) < 0)
				goto failed;
			if (context->backend->remove_path(NULL, normalized,
							  source_type) < 0)
				goto failed;
		} else if (fm_copy_path(context, normalized, target, source_type) < 0) {
			if (errno == ECANCELED) {
				(void)fm_map_set_bool(result, "ok", false);
				(void)fm_map_set_int(result, "cancelled", 1);
				(void)fm_progress_write(context, ++processed, count);
				break;
			}
			goto failed;
		}
		if (!move && atomic_load(&context->cancel_requested)) {
			(void)context->backend->remove_path(NULL, target, source_type);
			(void)fm_map_set_bool(result, "ok", false);
			(void)fm_map_set_int(result, "cancelled", 1);
			(void)fm_progress_write(context, ++processed, count);
			break;
		}
complete:
		fm_result_mark(result, "completed", normalized, true);
		(void)fm_progress_write(context, ++processed, count);
		continue;
failed:
		fm_error_note(context, normalized, errno);
		fm_result_mark(result, "failed", normalized, false);
		(void)fm_progress_write(context, ++processed, count);
		continue;
	}
	*out = result;
	return 0;
fail:
	ipcbus_value_free(result);
	return -1;
}

static void fm_transfer_job_free(fm_transfer_job *job)
{
	if (!job)
		return;
	for (size_t index = 0; index < job->count; index++)
		free(job->sources[index]);
	free(job->sources);
	free(job->destination);
	free(job);
}

static char *fm_transfer_summary(const ipcbus_value *result)
{
	int64_t completed = 0, failed = 0, cancelled = 0;
	size_t conflicts;
	char *text;
	int length;

	(void)ipcbus_value_as_int(ipcbus_value_get(result, "completed"),
				  &completed);
	(void)ipcbus_value_as_int(ipcbus_value_get(result, "failed"), &failed);
	(void)ipcbus_value_as_int(ipcbus_value_get(result, "cancelled"),
				  &cancelled);
	conflicts = ipcbus_value_count(ipcbus_value_get(result, "conflicts"));
	length = snprintf(NULL, 0, "%lld %lld %lld %zu",
			  (long long)completed, (long long)failed,
			  (long long)cancelled, conflicts);
	if (length < 0 || !(text = malloc((size_t)length + 1U)))
		return NULL;
	snprintf(text, (size_t)length + 1U, "%lld %lld %lld %zu",
		 (long long)completed, (long long)failed,
		 (long long)cancelled, conflicts);
	return text;
}

static int fm_transfer_work(void *opaque, char **out, size_t *length)
{
	fm_transfer_job *job = opaque;
	ipcbus_value *sources = NULL, *result = NULL;
	char *summary = NULL;
	int error = 0;

	if (!job || !out || !length) {
		fm_transfer_job_free(job);
		return EINVAL;
	}
	sources = ipcbus_value_array();
	if (!sources)
		error = ENOMEM;
	for (size_t index = 0; !error && index < job->count; index++)
		if (ipcbus_value_append(sources,
					ipcbus_value_string(job->sources[index])) < 0)
			error = ENOMEM;
	if (!error && fm_transfer_with_policy(job->context, sources,
					      job->destination, job->move,
					      job->policy, &result) < 0)
		error = errno ? errno : EIO;
	if (!error && !(summary = fm_transfer_summary(result)))
		error = ENOMEM;
	if (!error) {
		*out = summary;
		*length = strlen(summary);
		summary = NULL;
	}
	free(summary);
	ipcbus_value_free(result);
	ipcbus_value_free(sources);
	atomic_store(&job->context->work_active, false);
	fm_progress_write(job->context, job->count, job->count);
	fm_transfer_job_free(job);
	return error;
}

static int fm_transfer_job_copy(fm_transfer_job **out,
	fm_context *context, const ipcbus_value *sources,
	const char *destination, bool move, const char *policy)
{
	fm_transfer_job *job;

	if (!sources || ipcbus_value_type(sources) != IPCBUS_TYPE_ARRAY ||
	    !destination || !policy || !out)
		return -1;
	if (!(job = calloc(1, sizeof(*job))))
		return -1;
	job->context = context;
	job->count = ipcbus_value_count(sources);
	job->sources = calloc(job->count ? job->count : 1U,
			      sizeof(*job->sources));
	job->destination = strdup(destination);
	job->move = move;
	if (!job->sources || !job->destination ||
	    strlcpy(job->policy, policy, sizeof(job->policy)) >=
	    sizeof(job->policy))
		goto fail;
	for (size_t index = 0; index < job->count; index++) {
		const char *source = ipcbus_value_as_string(
			ipcbus_value_at(sources, index), NULL);
		if (!source || !(job->sources[index] = strdup(source)))
			goto fail;
	}
	*out = job;
	return 0;
fail:
	fm_transfer_job_free(job);
	return -1;
}

static int fm_transfer_start(struct script *script, script_value *args,
	bool move, const char *policy, script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *destination = ipcbus_value_as_string(args[1].value, NULL);
	fm_transfer_job *job = NULL;
	int progress_fd = -1;
	uint64_t watch = 0, work = 0;
	ipcbus_value *started = NULL;

	if (!destination || atomic_load(&context->work_active) ||
	    !context->host || !context->host->submit_work ||
	    fm_transfer_job_copy(&job, context, args[0].value, destination,
				 move, policy) < 0)
		return -1;
	progress_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (progress_fd < 0)
		goto fail;
	if (!context->host->watch_fd ||
	    context->host->watch_fd(context->host->ctx, progress_fd,
				    POLLIN, "fm.transfer_progress",
				    context, &watch) < 0)
		goto fail;
	context->progress_fd = progress_fd;
	context->progress_watch = watch;
	progress_fd = -1;
	fm_error_clear(context);
	atomic_store(&context->cancel_requested, false);
	atomic_store(&context->work_active, true);
	started = ipcbus_value_map();
	if (!started)
		goto fail_active;
	if (context->host->submit_work(context->host->ctx, fm_transfer_work,
				       job, "fm.transfer_done", &work) < 0) {
		goto fail_active;
	}
	if (!started ||
	    fm_map_set_bool(started, "started", true) < 0 ||
	    fm_map_set_int(started, "id", (int64_t)work) < 0) {
		ipcbus_value_free(started);
		atomic_store(&context->cancel_requested, true);
		fm_progress_close(context);
		return -1;
	}
	result->value = started;
	return 0;
fail:
	if (progress_fd >= 0)
		close(progress_fd);
fail_active:
	atomic_store(&context->work_active, false);
	fm_progress_close(context);
	fm_transfer_job_free(job);
	return -1;
}

static int fm_transfer(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	bool move;

	(void)count;
	if (!ipcbus_value_as_bool(args[2].value, &move))
		return -1;
	return fm_transfer_start(script, args, move, "ask", result);
}

static int fm_transfer_resolve(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	const char *policy;
	bool move;

	(void)count;
	policy = ipcbus_value_as_string(args[3].value, NULL);
	if (!policy || !ipcbus_value_as_bool(args[2].value, &move))
		return -1;
	return fm_transfer_start(script, args, move, policy, result);
}

static int fm_remove_many(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	ipcbus_value *out = NULL;

	(void)count;
	if (fm_result_new(&out) < 0)
		return -1;
	/* A running transfer reports its own failures. */
	if (!atomic_load(&context->work_active))
		fm_error_clear(context);
	for (size_t index = 0; index < ipcbus_value_count(args[0].value); index++) {
		const char *path = ipcbus_value_as_string(
			ipcbus_value_at(args[0].value, index), NULL);
		ipcbus_value *info = NULL;
		const char *type;
		gui_file_manager_entry_type entry_type = GUI_FILE_MANAGER_ENTRY_FILE;

		if (!path || fm_stat_value(path, &info) < 0) {
			fm_error_note(context, path, errno);
			fm_result_mark(out, "failed", path ? path : "", false);
			continue;
		}
		type = ipcbus_value_as_string(ipcbus_value_get(info, "type"), NULL);
		if (type && !strcmp(type, "directory"))
			entry_type = GUI_FILE_MANAGER_ENTRY_DIRECTORY;
		else if (type && !strcmp(type, "symlink"))
			entry_type = GUI_FILE_MANAGER_ENTRY_SYMLINK;
		ipcbus_value_free(info);
		if (context->backend->remove_path(NULL, path, entry_type) < 0) {
			fm_error_note(context, path, errno);
			fm_result_mark(out, "failed", path, false);
		} else
			fm_result_mark(out, "completed", path, true);
	}
	result->value = out;
	return 0;
}

/* Forked twice: init reaps the launcher, which apphost would not. */
static int fm_spawn_open(const char *path, bool choose)
{
	char *arguments[6];
	size_t count = 0;
	pid_t child;
	int status;

	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	arguments[count++] = "/bin/desktopd";
	arguments[count++] = "open";
	if (choose)
		arguments[count++] = "--choose";
	arguments[count++] = "--";
	arguments[count++] = (char *)path;
	arguments[count] = NULL;
	if ((child = fork()) < 0)
		return -1;
	if (!child) {
		pid_t launcher = fork();

		if (!launcher) {
			execv(arguments[0], arguments);
			_exit(127);
		}
		_exit(launcher < 0 ? 1 : 0);
	}
	while (waitpid(child, &status, 0) < 0)
		if (errno != EINTR)
			return -1;
	if (!WIFEXITED(status) || WEXITSTATUS(status)) {
		errno = EAGAIN;
		return -1;
	}
	return 0;
}

static int fm_open(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	(void)script;
	(void)count;
	(void)result;
	return fm_spawn_open(ipcbus_value_as_string(args[0].value, NULL), false);
}

static int fm_open_choose(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	(void)script;
	(void)count;
	(void)result;
	return fm_spawn_open(ipcbus_value_as_string(args[0].value, NULL), true);
}

static int fm_mountable(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *path = ipcbus_value_as_string(args[0].value, NULL);

	(void)script;
	(void)count;
	result->value = ipcbus_value_bool(
		path && gui_file_manager_path_mountable(path));
	return result->value ? 0 : -1;
}

static int fm_last_error(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	ipcbus_value *map;

	(void)args;
	(void)count;
	if (atomic_load(&context->work_active)) {
		errno = EBUSY;
		return -1;
	}
	map = ipcbus_value_map();
	if (!map || fm_map_set_string(map, "path", context->error_path) < 0 ||
	    fm_map_set_string(map, "text", context->error_code ?
			      strerror(context->error_code) : "") < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int fm_error_text(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	int64_t number;

	(void)script;
	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &number) || number <= 0 ||
	    number > INT_MAX) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_string(strerror((int)number));
	return result->value ? 0 : -1;
}

static int fm_press(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	ipcbus_value *map = ipcbus_value_map();

	(void)args;
	(void)count;
	if (!map || fm_map_set_bool(map, "touch", context->press_touch) < 0 ||
	    fm_map_set_bool(map, "key", context->press_key) < 0 ||
	    fm_map_set_bool(map, "ctrl", context->control != 0) < 0 ||
	    fm_map_set_bool(map, "shift", context->shift != 0) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static void fm_modifier(uint8_t *held, unsigned bit, bool down)
{
	if (down)
		*held |= (uint8_t)bit;
	else
		*held &= (uint8_t)~bit;
}

/* Only looks: every event still reaches the widgets. */
static bool fm_window_input(const struct window_event *event, void *opaque)
{
	fm_context *context = opaque;
	bool down;

	switch (event->type) {
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_STYLUS_DOWN:
		context->press_touch = true;
		context->press_key = false;
		break;
	case WINDOW_EVENT_POINTER_BUTTON:
		if (event->input.input_value)
			context->press_touch = context->press_key = false;
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		down = event->input.input_value != 0;
		if (event->input.input_code == KEY_LEFTCTRL ||
		    event->input.input_code == KEY_RIGHTCTRL)
			fm_modifier(&context->control,
				event->input.input_code == KEY_LEFTCTRL ? 1U : 2U, down);
		else if (event->input.input_code == KEY_LEFTSHIFT ||
			 event->input.input_code == KEY_RIGHTSHIFT)
			fm_modifier(&context->shift,
				event->input.input_code == KEY_LEFTSHIFT ? 1U : 2U, down);
		else if (down && (event->input.input_code == KEY_ENTER ||
				  event->input.input_code == KEY_KPENTER))
			context->press_key = true;
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		context->control = context->shift = 0;
		break;
	default:
		break;
	}
	return false;
}

static int fm_clipboard_set(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	bool move;
	size_t item_count;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_bool(args[1].value, &move)) {
		errno = EINVAL;
		return -1;
	}
	item_count = ipcbus_value_count(args[0].value);
	if (item_count > SIZE_MAX / sizeof(*context->clipboard)) {
		errno = EOVERFLOW;
		return -1;
	}
	{
		char **clipboard = calloc(item_count ? item_count : 1U,
					 sizeof(*clipboard));

		if (!clipboard)
			return -1;
		for (size_t index = 0; index < item_count; index++) {
			const char *path = ipcbus_value_as_string(
				ipcbus_value_at(args[0].value, index), NULL);

			if (!path || !path[0] || !(clipboard[index] = strdup(path))) {
				for (size_t at = 0; at < index; at++)
					free(clipboard[at]);
				free(clipboard);
				errno = path ? errno : EINVAL;
				return -1;
			}
		}
		for (size_t index = 0; index < context->clipboard_count; index++)
			free(context->clipboard[index]);
		free(context->clipboard);
		context->clipboard = clipboard;
	}
	context->clipboard_count = item_count;
	context->clipboard_move = move;
	return 0;
}

static int fm_clipboard_get(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *paths = ipcbus_value_array();

	(void)args;
	(void)count;
	if (!map || !paths || fm_map_set_bool(map, "move", context->clipboard_move) < 0)
		goto fail;
	for (size_t index = 0; index < context->clipboard_count; index++)
		if (ipcbus_value_append(paths,
					ipcbus_value_string(context->clipboard[index])) < 0)
			goto fail;
	if (ipcbus_value_set(map, "paths", paths) < 0)
		goto fail;
	result->value = map;
	return 0;
fail:
	ipcbus_value_free(paths);
	ipcbus_value_free(map);
	return -1;
}

static int fm_clipboard_clear(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	(void)result;
	for (size_t index = 0; index < context->clipboard_count; index++)
		free(context->clipboard[index]);
	context->clipboard_count = 0;
	context->clipboard_move = false;
	return 0;
}

static int fm_cancel(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	(void)result;
	atomic_store(&context->cancel_requested, true);
	return 0;
}

static int fm_progress_read(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	uint64_t signal;
	size_t done, total;
	ipcbus_value *map;

	(void)args;
	(void)count;
	if (context->progress_fd < 0) {
		errno = ENOENT;
		return -1;
	}
	while (read(context->progress_fd, &signal, sizeof(signal)) < 0) {
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			break;
		return -1;
	}
	done = atomic_load(&context->progress_done);
	total = atomic_load(&context->progress_total);
	map = ipcbus_value_map();
	if (!map || fm_map_set_int(map, "done",
				   done > INT64_MAX ? INT64_MAX : (int64_t)done) < 0 ||
	    fm_map_set_int(map, "total",
			   total > INT64_MAX ? INT64_MAX : (int64_t)total) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int fm_progress_close_api(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	(void)result;
	fm_progress_close(context);
	return 0;
}

static void fm_stop(void *opaque)
{
	fm_context *context = opaque;

	if (!context)
		return;
	atomic_store(&context->cancel_requested, true);
	for (size_t slot = 0; slot < FM_VIEWS; slot++) {
		if (context->views[slot])
			atomic_store(&context->views[slot]->cancel, true);
		if (context->pending[slot])
			atomic_store(&context->pending[slot]->cancel, true);
	}
	for (fm_view *view = context->retired; view; view = view->next)
		atomic_store(&view->cancel, true);
}

static const script_api fm_apis[] = {
	{"fm.load", "sbb", 'v', fm_load},
	{"fm.choose", "s", 'v', fm_choose},
	{"fm.choose_close", "", '-', fm_choose_close},
	{"fm.view_take", "i", 'v', fm_view_take},
	{"fm.view_cancel", "", '-', fm_view_cancel},
	{"fm.item", "ii", 'v', fm_item},
	{"fm.key", "iii", 's', fm_key},
	{"fm.locate", "isi", 'v', fm_locate},
	{"fm.find", "s", 'v', fm_find},
	{"fm.cursor", "", 'v', fm_cursor},
	{"fm.sort", "sb", 'v', fm_sort},
	{"fm.select", "is", 'v', fm_select},
	{"fm.select_all", "", 'v', fm_select_all},
	{"fm.select_none", "", 'v', fm_select_none},
	{"fm.selected", "", 'v', fm_selected},
	{"fm.selected_count", "", 'v', fm_selected_count},
	{"fm.stat", "s", 'v', fm_stat},
	{"fm.mkdir", "s", '-', fm_mkdir},
	{"fm.remove", "s", '-', fm_remove},
	{"fm.remove_many", "a", 'v', fm_remove_many},
	{"fm.rename", "ss", '-', fm_rename},
	{"fm.transfer", "asb", 'v', fm_transfer},
	{"fm.transfer_resolve", "asbs", 'v', fm_transfer_resolve},
	{"fm.search_start", "ss", 'v', fm_search_start},
	{"fm.open", "s", '-', fm_open},
	{"fm.open_choose", "s", '-', fm_open_choose},
	{"fm.mountable", "s", 'v', fm_mountable},
	{"fm.last_error", "", 'v', fm_last_error},
	{"fm.error_text", "i", 's', fm_error_text},
	{"fm.press", "", 'v', fm_press},
	{"fm.clipboard_set", "asb", '-', fm_clipboard_set},
	{"fm.clipboard_get", "", 'v', fm_clipboard_get},
	{"fm.clipboard_clear", "", '-', fm_clipboard_clear},
	{"fm.cancel", "", '-', fm_cancel},
	{"fm.progress_read", "", 'v', fm_progress_read},
	{"fm.progress_close", "", '-', fm_progress_close_api},
};

static void fm_fini(void *opaque)
{
	fm_context *context = opaque;

	if (!context)
		return;
	fm_progress_close(context);
	/* The host has joined the works before this; it skips it otherwise. */
	for (size_t slot = 0; slot < FM_VIEWS; slot++) {
		fm_view_free(context->views[slot]);
		context->views[slot] = NULL;
		fm_view_free(context->pending[slot]);
		context->pending[slot] = NULL;
	}
	while (context->retired) {
		fm_view *view = context->retired;

		context->retired = view->next;
		fm_view_free(view);
	}
	for (size_t index = 0; index < context->clipboard_count; index++)
		free(context->clipboard[index]);
	free(context->clipboard);
	context->clipboard = NULL;
	context->clipboard_count = 0;
}

int aux_app_native_init(const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out, void **opaque_out)
{
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	memset(&fm_global, 0, sizeof(fm_global));
	fm_global.backend = gui_file_manager_posix_backend();
	fm_global.host = host;
	fm_global.progress_fd = -1;
	atomic_init(&fm_global.cancel_requested, false);
	atomic_init(&fm_global.work_active, false);
	atomic_init(&fm_global.progress_done, 0);
	atomic_init(&fm_global.progress_total, 0);
	file_manager_posix_context_init(&fm_global.posix, 0);
	if (host->register_apis(host->ctx, fm_apis,
				       sizeof(fm_apis) / sizeof(*fm_apis), &fm_global) < 0 ||
	    !host->watch_window ||
	    host->watch_window(host->ctx, fm_window_input, &fm_global,
			       &fm_global.input_watch) < 0) {
		fm_fini(&fm_global);
		return -1;
	}
	if (host->set_stop && host->set_stop(host->ctx, fm_stop, &fm_global) < 0) {
		fm_fini(&fm_global);
		return -1;
	}
	if (fini_out)
		*fini_out = fm_fini;
	if (opaque_out)
		*opaque_out = &fm_global;
	return 0;
}
