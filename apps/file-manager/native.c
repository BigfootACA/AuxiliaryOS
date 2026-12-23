/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the XML file manager.
 *
 * Directory traversal, path handling and tree operations deliberately use the
 * same POSIX backend as the built-in file manager.  The script layer only
 * owns presentation state (selection, sorting and bookmarks).
 */

#include "file-manager-private.h"
#include "posix-tree.h"
#include <ctype.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <limits.h>
#include <script/script.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct fm_context fm_context;
typedef struct fm_entry_buffer fm_entry_buffer;

struct fm_context {
	file_manager_posix_context posix;
	const gui_file_manager_backend_ops *backend;
	char **clipboard;
	size_t clipboard_count;
	bool clipboard_move;
	bool cancel_requested;
};

struct fm_entry_buffer {
	gui_file_manager_entry *entries;
	size_t count;
	size_t capacity;
};

static fm_context fm_global;

static fm_context *fm_get_context(struct script *script)
{
	fm_context *context = script_call_data(script);

	return context ? context : &fm_global;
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

static int fm_entry_append(fm_entry_buffer *buffer,
	const gui_file_manager_entry *entry)
{
	gui_file_manager_entry *grown;
	size_t capacity;

	if (buffer->count == buffer->capacity) {
		capacity = buffer->capacity ? buffer->capacity * 2U : 64U;
		if (capacity < buffer->capacity ||
		    capacity > SIZE_MAX / sizeof(*grown)) {
			errno = EOVERFLOW;
			return -1;
		}
		grown = realloc(buffer->entries, capacity * sizeof(*grown));
		if (!grown)
			return -1;
		buffer->entries = grown;
		buffer->capacity = capacity;
	}
	buffer->entries[buffer->count++] = *entry;
	return 0;
}

static void fm_entry_buffer_release(fm_entry_buffer *buffer)
{
	if (!buffer)
		return;
	free(buffer->entries);
	*buffer = (fm_entry_buffer){0};
}

static int fm_read_directory(fm_context *context, const char *path,
	fm_entry_buffer *buffer)
{
	char normalized[GUI_FILE_MANAGER_PATH_MAX];
	void *handle = NULL;
	int saved = 0;
	bool done = false;

	if (!context || !path || !buffer ||
	    gui_file_manager_path_normalize(path, normalized,
					    sizeof(normalized)) < 0)
		return -1;
	if (context->backend->directory_open(NULL, normalized, &handle) < 0)
		return -1;
	for (;;) {
		gui_file_manager_entry entries[64];
		size_t count = 0;

		if (context->backend->directory_read(NULL, handle, entries,
						     sizeof(entries) / sizeof(entries[0]),
						     &count, &done) < 0) {
			saved = errno;
			break;
		}
		if (count > sizeof(entries) / sizeof(entries[0])) {
			saved = EPROTO;
			break;
		}
		for (size_t index = 0; index < count; index++) {
			if (fm_entry_append(buffer, &entries[index]) < 0) {
				saved = errno;
				break;
			}
		}
		if (saved)
			break;
		if (done)
			break;
		if (!count) {
			saved = EPROTO;
			break;
		}
	}
	if (context->backend->directory_close(NULL, handle) < 0 && !saved)
		saved = errno;
	if (saved) {
		fm_entry_buffer_release(buffer);
		errno = saved;
		return -1;
	}
	return 0;
}

static int fm_entry_value(const gui_file_manager_entry *entry,
	const char *directory, ipcbus_value *array)
{
	ipcbus_value *map;
	char path[GUI_FILE_MANAGER_PATH_MAX];
	int64_t size;

	if (gui_file_manager_path_join(directory, entry->name, path,
				       sizeof(path)) < 0)
		return -1;
	map = ipcbus_value_map();
	if (!map)
		return -1;
	size = entry->size > INT64_MAX ? INT64_MAX : (int64_t)entry->size;
	if (fm_map_set_string(map, "name", entry->name) < 0 ||
	    fm_map_set_string(map, "path", path) < 0 ||
	    fm_map_set_string(map, "type", fm_type_name(entry->type)) < 0 ||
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
		return -1;
	}
	if (ipcbus_value_append(array, map) < 0)
		return -1;
	return 0;
}

static int fm_list(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	fm_entry_buffer buffer = {0};
	ipcbus_value *array;
	const char *path;
	char normalized[GUI_FILE_MANAGER_PATH_MAX];

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || gui_file_manager_path_normalize(path, normalized,
						     sizeof(normalized)) < 0)
		return -1;
	if (fm_read_directory(context, normalized, &buffer) < 0)
		return -1;
	array = ipcbus_value_array();
	if (!array)
		goto fail;
	for (size_t index = 0; index < buffer.count; index++)
		if (fm_entry_value(&buffer.entries[index], normalized, array) < 0)
			goto fail_array;
	fm_entry_buffer_release(&buffer);
	result->value = array;
	return 0;
fail_array:
	ipcbus_value_free(array);
fail:
	fm_entry_buffer_release(&buffer);
	return -1;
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
	fm_context *context = fm_get_context(script);
	const char *source, *destination;

	(void)count;
	(void)result;
	source = ipcbus_value_as_string(args[0].value, NULL);
	destination = ipcbus_value_as_string(args[1].value, NULL);
	if (!source || !destination || !source[0] || !destination[0]) {
		errno = EINVAL;
		return -1;
	}
	return context->backend->rename_path(NULL, source, destination);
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
		if (lstat(output, &status) < 0 && errno == ENOENT)
			return 0;
	}
	errno = EEXIST;
	return -1;
}

static int fm_transfer_with_policy(fm_context *context,
	const ipcbus_value *sources, const char *destination, bool move,
	const char *policy, ipcbus_value **out)
{
	ipcbus_value *result = NULL;
	char directory[GUI_FILE_MANAGER_PATH_MAX];
	size_t count;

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
			fm_result_mark(result, "failed", source ? source : "", false);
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
			errno = EINVAL;
			fm_result_mark(result, "failed", normalized, false);
			continue;
		}
		if (!lstat(target, &target_status)) {
			if (!strcmp(policy, "ask")) {
				ipcbus_value *conflict = ipcbus_value_map();

				if (!conflict || fm_map_set_string(conflict, "source",
								 normalized) < 0 ||
				    fm_map_set_string(conflict, "target", target) < 0 ||
				    ipcbus_value_append(ipcbus_value_get(result, "conflicts"),
							      conflict) < 0) {
					ipcbus_value_free(conflict);
					goto fail;
				}
				(void)fm_map_set_bool(result, "ok", false);
				continue;
			}
			if (!strcmp(policy, "skip")) {
				(void)fm_result_path(result, "skipped_paths", normalized);
				(void)fm_map_set_int(result, "skipped",
							ipcbus_value_count(ipcbus_value_get(
								result, "skipped_paths")));
				continue;
			}
			if (!strcmp(policy, "cancel"))
				break;
			if (!strcmp(policy, "rename")) {
				if (fm_unique_target(target, target, sizeof(target)) < 0)
					goto fail;
			} else if (!strcmp(policy, "replace")) {
				if (context->backend->remove_path(NULL, target,
							  fm_type_from_stat(&target_status)) < 0)
					goto fail;
			}
		}
		if (context->cancel_requested) {
			(void)fm_map_set_bool(result, "ok", false);
			(void)fm_map_set_int(result, "cancelled", 1);
			break;
		}
		if (move) {
			int rename_result = context->backend->rename_path(NULL, normalized,
								       target);

			if (rename_result == 0)
				goto complete;
			if (errno != EXDEV)
				goto failed;
			if (context->backend->copy_path(NULL, normalized, target,
								source_type) < 0)
				goto failed;
			if (context->backend->remove_path(NULL, normalized,
							  source_type) < 0)
				goto failed;
		} else if (context->backend->copy_path(NULL, normalized, target,
							source_type) < 0) {
			goto failed;
		}
complete:
		fm_result_mark(result, "completed", normalized, true);
		continue;
failed:
		fm_result_mark(result, "failed", normalized, false);
		continue;
	}
	*out = result;
	return 0;
fail:
	ipcbus_value_free(result);
	return -1;
}

static int fm_transfer(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *destination;
	bool move;
	ipcbus_value *value = NULL;

	(void)count;
	destination = ipcbus_value_as_string(args[1].value, NULL);
	if (!destination || !ipcbus_value_as_bool(args[2].value, &move) ||
	    fm_transfer_with_policy(context, args[0].value, destination, move,
				    "ask", &value) < 0)
		return -1;
	result->value = value;
	return 0;
}

static int fm_transfer_resolve(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *destination, *policy;
	bool move;
	ipcbus_value *value = NULL;

	(void)count;
	destination = ipcbus_value_as_string(args[1].value, NULL);
	policy = ipcbus_value_as_string(args[3].value, NULL);
	if (!destination || !policy || !ipcbus_value_as_bool(args[2].value, &move) ||
	    fm_transfer_with_policy(context, args[0].value, destination, move,
				    policy, &value) < 0)
		return -1;
	result->value = value;
	return 0;
}

static int fm_remove_many(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	fm_context *context = fm_get_context(script);
	ipcbus_value *out = NULL;

	(void)count;
	if (fm_result_new(&out) < 0)
		return -1;
	for (size_t index = 0; index < ipcbus_value_count(args[0].value); index++) {
		const char *path = ipcbus_value_as_string(
			ipcbus_value_at(args[0].value, index), NULL);
		ipcbus_value *info = NULL;
		const char *type;
		gui_file_manager_entry_type entry_type = GUI_FILE_MANAGER_ENTRY_FILE;

		if (!path || fm_stat_value(path, &info) < 0) {
			fm_result_mark(out, "failed", path ? path : "", false);
			continue;
		}
		type = ipcbus_value_as_string(ipcbus_value_get(info, "type"), NULL);
		if (type && !strcmp(type, "directory"))
			entry_type = GUI_FILE_MANAGER_ENTRY_DIRECTORY;
		else if (type && !strcmp(type, "symlink"))
			entry_type = GUI_FILE_MANAGER_ENTRY_SYMLINK;
		ipcbus_value_free(info);
		if (context->backend->remove_path(NULL, path, entry_type) < 0)
			fm_result_mark(out, "failed", path, false);
		else
			fm_result_mark(out, "completed", path, true);
	}
	result->value = out;
	return 0;
}

static bool fm_text_contains(const char *name, const char *query)
{
	size_t name_length, query_length;

	if (!query || !query[0])
		return true;
	name_length = strlen(name);
	query_length = strlen(query);
	if (query_length > name_length)
		return false;
	for (size_t start = 0; start + query_length <= name_length; start++) {
		size_t index;
		for (index = 0; index < query_length; index++)
			if (tolower((unsigned char)name[start + index]) !=
			    tolower((unsigned char)query[index]))
				break;
		if (index == query_length)
			return true;
	}
	return false;
}

static int fm_search_directory(fm_context *context, const char *directory,
	const char *query, ipcbus_value *array)
{
	fm_entry_buffer buffer = {0};
	int result = -1;

	if (fm_read_directory(context, directory, &buffer) < 0)
		return -1;
	for (size_t index = 0; index < buffer.count; index++) {
		gui_file_manager_entry *entry = &buffer.entries[index];
		char path[GUI_FILE_MANAGER_PATH_MAX];

		if (gui_file_manager_path_join(directory, entry->name, path,
					       sizeof(path)) < 0)
			goto out;
		if (fm_text_contains(entry->name, query) &&
		    fm_entry_value(entry, directory, array) < 0)
			goto out;
		if (entry->type == GUI_FILE_MANAGER_ENTRY_DIRECTORY &&
		    fm_search_directory(context, path, query, array) < 0)
			goto out;
	}
	result = 0;
out:
	fm_entry_buffer_release(&buffer);
	return result;
}

static int fm_search(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *directory, *query;
	char normalized[GUI_FILE_MANAGER_PATH_MAX];
	ipcbus_value *array;

	(void)count;
	directory = ipcbus_value_as_string(args[0].value, NULL);
	query = ipcbus_value_as_string(args[1].value, NULL);
	if (!directory || !query || gui_file_manager_path_normalize(directory,
						       normalized, sizeof(normalized)) < 0)
		return -1;
	array = ipcbus_value_array();
	if (!array || fm_search_directory(context, normalized, query, array) < 0) {
		ipcbus_value_free(array);
		return -1;
	}
	result->value = array;
	return 0;
}

static int fm_open(struct script *script, script_value *args, size_t count,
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
	return file_manager_posix_launch_open(&context->posix, path, false);
}

static int fm_mount(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);
	const char *path;

	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !gui_file_manager_path_mountable(path)) {
		errno = EINVAL;
		return -1;
	}
	return context->backend->run_action(&context->posix, path,
					   GUI_FILE_MANAGER_BACKEND_MOUNT);
}

static int fm_ramdisk(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	fm_context *context = fm_get_context(script);

	(void)args;
	(void)count;
	(void)result;
	return context->backend->run_action(&context->posix, "",
					   GUI_FILE_MANAGER_BACKEND_RAMDISK);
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
	context->cancel_requested = true;
	return 0;
}

static const script_api fm_apis[] = {
	{"fm.list", "s", 'v', fm_list},
	{"fm.stat", "s", 'v', fm_stat},
	{"fm.mkdir", "s", '-', fm_mkdir},
	{"fm.remove", "s", '-', fm_remove},
	{"fm.remove_many", "a", 'v', fm_remove_many},
	{"fm.rename", "ss", '-', fm_rename},
	{"fm.transfer", "asb", 'v', fm_transfer},
	{"fm.transfer_resolve", "asbs", 'v', fm_transfer_resolve},
	{"fm.search", "ss", 'v', fm_search},
	{"fm.open", "s", '-', fm_open},
	{"fm.mount", "s", '-', fm_mount},
	{"fm.ramdisk", "", '-', fm_ramdisk},
	{"fm.clipboard_set", "asb", '-', fm_clipboard_set},
	{"fm.clipboard_get", "", 'v', fm_clipboard_get},
	{"fm.clipboard_clear", "", '-', fm_clipboard_clear},
	{"fm.cancel", "", '-', fm_cancel},
};

static void fm_fini(void *opaque)
{
	fm_context *context = opaque;

	if (!context)
		return;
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
	file_manager_posix_context_init(&fm_global.posix, 0);
	if (host->register_apis(host->ctx, fm_apis,
				       sizeof(fm_apis) / sizeof(*fm_apis), &fm_global) < 0) {
		fm_fini(&fm_global);
		return -1;
	}
	if (fini_out)
		*fini_out = fm_fini;
	if (opaque_out)
		*opaque_out = &fm_global;
	return 0;
}
