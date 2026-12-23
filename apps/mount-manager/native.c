/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the XML mount manager.
 *
 * The policy and IPC client are the same model used by the built-in mount
 * manager.  In particular, this library never invokes mount(2) itself.
 */

#include "mount-manager-private.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <limits.h>
#include <script/script.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct mnt_context mnt_context;

struct mnt_context {
	mount_manager_model model;
	bool loaded;
};

static mnt_context mnt_global;

static mnt_context *mnt_get_context(struct script *script)
{
	mnt_context *context = script_call_data(script);

	return context ? context : &mnt_global;
}

static int mnt_map_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int mnt_map_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int mnt_map_bool(ipcbus_value *map, const char *key, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int mnt_list(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	mnt_context *context = mnt_get_context(script);
	bool show_all = false;
	ipcbus_value *array;

	if (count && !ipcbus_value_as_bool(args[0].value, &show_all)) {
		errno = EINVAL;
		return -1;
	}
	if (mount_manager_model_load(&context->model, show_all) < 0)
		return -1;
	context->loaded = true;
	array = ipcbus_value_array();
	if (!array)
		return -1;
	for (size_t index = 0; index < context->model.count; index++) {
		const struct toolbox_mount_info *entry =
			&context->model.entries[index];
		ipcbus_value *map;
		char details[TOOLBOX_MOUNT_SOURCE_MAX +
			TOOLBOX_MOUNT_TYPE_MAX + 16U];

		if (!mount_manager_entry_visible(entry, show_all))
			continue;
		mount_manager_entry_details(entry, details, sizeof(details));
		map = ipcbus_value_map();
		if (!map)
			goto fail;
		if (mnt_map_string(map, "source", entry->source) < 0 ||
		    mnt_map_string(map, "target", entry->target) < 0 ||
		    mnt_map_string(map, "fstype", entry->filesystemtype) < 0 ||
		    mnt_map_string(map, "options", entry->options) < 0 ||
		    mnt_map_string(map, "detail", details) < 0 ||
		    mnt_map_int(map, "mount_id",
				entry->mount_id > INT64_MAX ? INT64_MAX :
				(int64_t)entry->mount_id) < 0 ||
		    mnt_map_int(map, "flags",
				entry->flags > INT64_MAX ? INT64_MAX :
				(int64_t)entry->flags) < 0 ||
		    mnt_map_bool(map, "readonly", !!(entry->flags & MS_RDONLY)) < 0) {
			ipcbus_value_free(map);
			goto fail;
		}
		if (ipcbus_value_append(array, map) < 0)
			goto fail;
	}
	result->value = array;
	return 0;
fail:
	ipcbus_value_free(array);
	return -1;
}

static int mnt_filesystems(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	char names[MOUNT_MANAGER_FILESYSTEM_MAX][MOUNT_MANAGER_FILESYSTEM_MAX];
	ipcbus_value *array;
	int found;

	(void)script;
	(void)args;
	(void)count;
	found = mount_manager_filesystems("/proc/filesystems", names,
					  MOUNT_MANAGER_FILESYSTEM_MAX);
	if (found < 0)
		return -1;
	array = ipcbus_value_array();
	if (!array)
		return -1;
	for (int index = 0; index < found; index++)
		if (ipcbus_value_append(array,
				ipcbus_value_string(names[index])) < 0) {
			ipcbus_value_free(array);
			return -1;
		}
	result->value = array;
	return 0;
}

static int mnt_mount(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *source, *target, *type, *options = "";

	(void)script;
	(void)result;
	source = ipcbus_value_as_string(args[0].value, NULL);
	target = ipcbus_value_as_string(args[1].value, NULL);
	type = ipcbus_value_as_string(args[2].value, NULL);
	if (count > 3)
		options = ipcbus_value_as_string(args[3].value, NULL);
	if (!source || !target || !type || !options ||
	    mount_manager_validate(source, target, type) < 0)
		return -1;
	return mount_manager_mount(source, target, type, options);
}

static int mnt_umount(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *target;

	(void)script;
	(void)count;
	(void)result;
	target = ipcbus_value_as_string(args[0].value, NULL);
	if (!target || !target[0]) {
		errno = EINVAL;
		return -1;
	}
	return mount_manager_unmount(target);
}

static int mnt_ramdisk(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *target, *size;

	(void)script;
	(void)count;
	(void)result;
	target = ipcbus_value_as_string(args[0].value, NULL);
	size = ipcbus_value_as_string(args[1].value, NULL);
	if (!target || !size || !target[0] || !size[0]) {
		errno = EINVAL;
		return -1;
	}
	return mount_manager_ramdisk(target, size);
}

static int mnt_validate(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	const char *source, *target, *type;
	ipcbus_value *map;

	(void)script;
	(void)count;
	source = ipcbus_value_as_string(args[0].value, NULL);
	target = ipcbus_value_as_string(args[1].value, NULL);
	type = ipcbus_value_as_string(args[2].value, NULL);
	if (!source || !target || !type ||
	    mount_manager_validate(source, target, type) < 0)
		return -1;
	map = ipcbus_value_map();
	if (!map || mnt_map_bool(map, "valid", true) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int mnt_ramdisk_validate(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	const char *target, *size;
	ipcbus_value *map;

	(void)script;
	(void)count;
	(void)result;
	target = ipcbus_value_as_string(args[0].value, NULL);
	size = ipcbus_value_as_string(args[1].value, NULL);
	if (!target || !size || !mount_manager_target_path_valid(target) ||
	    !mount_manager_size_valid(size)) {
		errno = EINVAL;
		return -1;
	}
	map = ipcbus_value_map();
	if (!map || mnt_map_bool(map, "valid", true) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int mnt_error_text_api(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	int64_t error;

	(void)script;
	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &error) ||
	    error < 0 || error > INT_MAX)
		return -1;
	result->value = ipcbus_value_string(mount_manager_error_text((int)error));
	return result->value ? 0 : -1;
}

static int mnt_ce_state_api(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	(void)script;
	(void)args;
	(void)count;
	result->value = ipcbus_value_int(mount_manager_ce_state());
	return result->value ? 0 : -1;
}

static int mnt_ce_unlock_api(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	const char *pin;
	int error = 0;

	(void)script;
	(void)count;
	(void)result;
	pin = ipcbus_value_as_string(args[0].value, NULL);
	if (!pin || (error = mount_manager_ce_unlock(pin))) {
		errno = error ? error : EINVAL;
		return -1;
	}
	return 0;
}

static const script_api mnt_apis[] = {
	{"mnt.list", "b?", 'v', mnt_list},
	{"mnt.filesystems", "", 'v', mnt_filesystems},
	{"mnt.mount", "sss?", '-', mnt_mount},
	{"mnt.umount", "s", '-', mnt_umount},
	{"mnt.ramdisk", "ss", '-', mnt_ramdisk},
	{"mnt.validate", "sss", 'v', mnt_validate},
	{"mnt.ramdisk_validate", "ss", 'v', mnt_ramdisk_validate},
	{"mnt.error_text", "i", 's', mnt_error_text_api},
	{"mnt.ce_state", "", 'i', mnt_ce_state_api},
	{"mnt.ce_unlock", "s", '-', mnt_ce_unlock_api},
};

static void mnt_fini(void *opaque)
{
	mnt_context *context = opaque;

	if (!context)
		return;
	mount_manager_model_clear(&context->model);
	context->loaded = false;
}

int aux_app_native_init(const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out, void **opaque_out)
{
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	memset(&mnt_global, 0, sizeof(mnt_global));
	if (host->register_apis(host->ctx, mnt_apis,
			       sizeof(mnt_apis) / sizeof(*mnt_apis), &mnt_global) < 0)
		return -1;
	if (fini_out)
		*fini_out = mnt_fini;
	if (opaque_out)
		*opaque_out = &mnt_global;
	return 0;
}
