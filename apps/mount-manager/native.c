/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the XML mount manager.
 *
 * The policy and IPC client are the same model used by the built-in mount
 * manager.  In particular, this library never invokes mount(2) itself.
 */

#include "mount-manager-private.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-window.h>
#include <ipcbus.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/window.h>

typedef struct mnt_context mnt_context;

struct mnt_context {
	mount_manager_model model;
	bool loaded;
	const aux_app_native_host *host;
	uint64_t input_watch;
	char pin[MOUNT_MANAGER_CE_PIN_MAX];
	size_t pin_length;
	bool pin_active;
	/* Translated by the script, which has the package's catalogue. */
	char pin_empty[128];
	char pin_refused[128];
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

/*
 * The Android PIN stays in this library: the keypad's events and the keys of
 * the window come here, and the script only hears how the page ended.
 */
static void mnt_pin_wipe(mnt_context *context)
{
	explicit_bzero(context->pin, sizeof(context->pin));
	context->pin_length = 0;
}

static void mnt_pin_label(mnt_context *context, const char *name, const char *text)
{
	lv_obj_t *label = context->host->find_widget(context->host->ctx, name);

	if (label)
		lv_label_set_text(label, text);
}

static void mnt_pin_show(mnt_context *context)
{
	char dots[MOUNT_MANAGER_CE_PIN_MAX + 1U];

	memset(dots, '*', context->pin_length);
	dots[context->pin_length] = '\0';
	mnt_pin_label(context, "pin_dots", dots);
	context->host->request_redraw(context->host->ctx);
}

static void mnt_secure_input(mnt_context *context, bool secure)
{
	lv_obj_t *screen = context->host->screen(context->host->ctx);
	aux_lv_window *window;

	if (screen && (window = aux_lv_window_for_display(lv_obj_get_display(screen))))
		(void)aux_lv_window_set_secure_input(window, secure);
}

static void mnt_pin_end(mnt_context *context)
{
	mnt_pin_wipe(context);
	if (!context->pin_active)
		return;
	context->pin_active = false;
	mnt_pin_show(context);
	mnt_secure_input(context, false);
}

/* result is "unlocked" or "cancelled". */
static void mnt_pin_done(mnt_context *context, const char *result)
{
	mnt_pin_end(context);
	(void)context->host->emit_event(context->host->ctx, "mnt.pin_done",
					"pin_page", "done", result);
}

static void mnt_pin_taken(void *opaque)
{
	mnt_pin_wipe(opaque);
}

static void mnt_pin_key(mnt_context *context, int key)
{
	int error;

	if (!context->pin_active)
		return;
	mnt_pin_label(context, "pin_error", "");
	if (key >= '0' && key <= '9') {
		if (context->pin_length < MOUNT_MANAGER_CE_PIN_MAX - 1U)
			context->pin[context->pin_length++] = (char)key;
	} else if (key == '\b') {
		if (context->pin_length)
			context->pin[--context->pin_length] = '\0';
	} else if (key == '\n') {
		if (!context->pin_length) {
			mnt_pin_label(context, "pin_error", context->pin_empty);
		} else {
			error = mount_manager_ce_unlock(context->pin,
							mnt_pin_taken, context);
			if (!error || error == EALREADY) {
				mnt_pin_done(context, "unlocked");
				return;
			}
			mnt_pin_label(context, "pin_error", error == EACCES ?
				context->pin_refused : strerror(error));
		}
	} else if (key == '\033') {
		mnt_pin_done(context, "cancelled");
		return;
	}
	mnt_pin_show(context);
}

static void mnt_pin_clicked(lv_event_t *event)
{
	mnt_pin_key(&mnt_global, (int)(intptr_t)lv_event_get_user_data(event));
}

static int mnt_key_character(uint16_t code)
{
	static const uint16_t keypad[] = {
		KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4,
		KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9,
	};

	if (code >= KEY_1 && code <= KEY_9)
		return '1' + (code - KEY_1);
	if (code == KEY_0)
		return '0';
	for (size_t index = 0; index < sizeof(keypad) / sizeof(*keypad); index++)
		if (keypad[index] == code)
			return '0' + (int)index;
	if (code == KEY_BACKSPACE)
		return '\b';
	if (code == KEY_ENTER || code == KEY_KPENTER)
		return '\n';
	return code == KEY_ESC ? '\033' : 0;
}

static bool mnt_window_input(const struct window_event *event, void *opaque)
{
	mnt_context *context = opaque;
	int key;

	if (!context->pin_active)
		return false;
	if (event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT) {
		mnt_pin_done(context, "cancelled");
		return false;
	}
	if (event->type != WINDOW_EVENT_KEYBOARD_KEY ||
	    event->input.input_type != EV_KEY ||
	    !(key = mnt_key_character(event->input.input_code)))
		return false;
	/* Releases are taken with their presses; only backspace repeats. */
	if (event->input.input_value == 1 ||
	    (event->input.input_value == 2 && key == '\b'))
		mnt_pin_key(context, key);
	return true;
}

static int mnt_pin_open(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	static const struct {
		const char *name;
		int key;
	} keys[] = {
		{"pin_0", '0'}, {"pin_1", '1'}, {"pin_2", '2'}, {"pin_3", '3'},
		{"pin_4", '4'}, {"pin_5", '5'}, {"pin_6", '6'}, {"pin_7", '7'},
		{"pin_8", '8'}, {"pin_9", '9'}, {"pin_back", '\b'},
		{"pin_submit", '\n'}, {"pin_cancel", '\033'},
	};
	mnt_context *context = mnt_get_context(script);
	lv_obj_t *screen = context->host->screen(context->host->ctx);
	const char *empty, *refused;
	aux_lv_window *window;
	int error = mount_manager_ce_state();

	(void)count;
	(void)result;
	empty = ipcbus_value_as_string(args[0].value, NULL);
	refused = ipcbus_value_as_string(args[1].value, NULL);
	if (!empty || !refused) {
		errno = EINVAL;
		return -1;
	}
	(void)strlcpy(context->pin_empty, empty, sizeof(context->pin_empty));
	(void)strlcpy(context->pin_refused, refused, sizeof(context->pin_refused));
	if (error) {
		errno = error;
		return -1;
	}
	if (!screen || !(window = aux_lv_window_for_display(lv_obj_get_display(screen))) ||
	    aux_lv_window_set_secure_input(window, true) < 0) {
		errno = EPERM;
		return -1;
	}
	for (size_t index = 0; index < sizeof(keys) / sizeof(*keys); index++) {
		lv_obj_t *button = context->host->find_widget(context->host->ctx,
							      keys[index].name);

		if (!button)
			continue;
		(void)lv_obj_remove_event_cb(button, mnt_pin_clicked);
		(void)lv_obj_add_event_cb(button, mnt_pin_clicked, LV_EVENT_CLICKED,
					  (void *)(intptr_t)keys[index].key);
	}
	mnt_pin_wipe(context);
	context->pin_active = true;
	mnt_pin_label(context, "pin_error", "");
	mnt_pin_show(context);
	return 0;
}

static int mnt_pin_close(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	(void)args;
	(void)count;
	(void)result;
	mnt_pin_end(mnt_get_context(script));
	return 0;
}

/* The same as the C program: no core file and no ptrace while it may hold a PIN. */
static int mnt_secret_process(void)
{
	struct rlimit none = {0};

	if (setrlimit(RLIMIT_CORE, &none) < 0 ||
	    prctl(PR_SET_DUMPABLE, 0UL, 0UL, 0UL, 0UL) < 0)
		return -1;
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
	{"mnt.pin_open", "ss", '-', mnt_pin_open},
	{"mnt.pin_close", "", '-', mnt_pin_close},
};

static void mnt_fini(void *opaque)
{
	mnt_context *context = opaque;

	if (!context)
		return;
	mnt_pin_wipe(context);
	context->pin_active = false;
	mount_manager_model_clear(&context->model);
	context->loaded = false;
}

int aux_app_native_init(const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out, void **opaque_out)
{
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->find_widget || !host->screen ||
	    !host->request_redraw || !host->emit_event || !host->watch_window) {
		errno = EINVAL;
		return -1;
	}
	if (mnt_secret_process() < 0)
		return -1;
	memset(&mnt_global, 0, sizeof(mnt_global));
	mnt_global.host = host;
	if (host->register_apis(host->ctx, mnt_apis,
			       sizeof(mnt_apis) / sizeof(*mnt_apis), &mnt_global) < 0 ||
	    host->watch_window(host->ctx, mnt_window_input, &mnt_global,
			       &mnt_global.input_watch) < 0)
		return -1;
	if (fini_out)
		*fini_out = mnt_fini;
	if (opaque_out)
		*opaque_out = &mnt_global;
	return 0;
}
