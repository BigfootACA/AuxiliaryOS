/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mount-manager-private.h"
#include<gui/i18n.h>
#include<ipcbus.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

const char *mount_manager_error_text(int error)
{
	switch (error) {
	case EFBIG:
		return _("Size exceeds half of the device memory");
	case ENOSPC:
		return _("Too many RAM disks are already mounted");
	case EACCES:
		return _("Target must be under /mnt or /media");
	case EBUSY:
		return _("Target is already a mount point");
	case ELOOP:
		return _("Target path contains a symbolic link");
	case ENOTDIR:
		return _("Target path is not a directory");
	default:
		return strerror(error);
	}
}

void mount_manager_entry_details(const struct toolbox_mount_info *entry,
	char *text, size_t length)
{
	if (!entry || !text || !length)
		return;
	snprintf(text, length, "%s  ·  %s%s", entry->source,
		 entry->filesystemtype, entry->flags & MS_RDONLY ? "  ·  ro" : "");
}

#define MOUNT_MANAGER_CE_PATH "/system/storage/AndroidData"
#define MOUNT_MANAGER_CE_REQUEST_MAX 256U

int mount_manager_ce_state(void)
{
	ipcbus_result result = {0};
	int error = 0, bus = ipcbus_create();

	if (bus < 0)
		return errno ? errno : EIO;
	if (ipcbus_read_property(bus, MOUNT_MANAGER_CE_PATH, "State", &result) < 0)
		error = errno ? errno : ENOENT;
	else {
		const char *state = ipcbus_view_string(result.value, NULL);
		if (!state)
			error = EPROTO;
		else if (!strcmp(state, "unlocked"))
			error = EALREADY;
		else if (!strcmp(state, "stopped"))
			error = EIO;
		else if (strcmp(state, "locked") && strcmp(state, "error"))
			error = ENODEV;
		ipcbus_result_release(bus, &result);
	}
	ipcbus_destroy(bus);
	return error;
}

/*
 * The PIN is encoded into one request buffer, which is wiped as soon as the call
 * returns. taken() lets the caller wipe its own copy before the call is made; it
 * runs on every path.
 */
int mount_manager_ce_unlock(const char *pin, void (*taken)(void *opaque),
	void *opaque)
{
	ipcbus_writer args = {0};
	ipcbus_result result = {0};
	uint64_t *request = NULL;
	size_t length = pin ? strnlen(pin, MOUNT_MANAGER_CE_PIN_MAX) : 0;
	int error = 0, bus;

	/* An empty PIN unlocks a user without a screen lock; the kernel refuses it for any other. */
	if (!pin || length >= MOUNT_MANAGER_CE_PIN_MAX)
		error = EINVAL;
	else if (!(request = calloc(1, MOUNT_MANAGER_CE_REQUEST_MAX)))
		error = ENOMEM;
	if (error) {
		if (taken)
			taken(opaque);
		return error;
	}
	ipcbus_writer_init(&args, request, MOUNT_MANAGER_CE_REQUEST_MAX);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args, "pin");
	ipcbus_write_string(&args, pin);
	ipcbus_write_map_end(&args);
	if (taken)
		taken(opaque);
	if (args.error)
		error = args.error;
	else if ((bus = ipcbus_create()) < 0)
		error = errno ? errno : EIO;
	else {
		if (ipcbus_call_method_writer(bus, MOUNT_MANAGER_CE_PATH, "Unlock",
					      &args, &result) < 0)
			error = errno ? errno : EIO;
		else {
			if (result.status < 0)
				error = -result.status;
			ipcbus_result_release(bus, &result);
		}
		ipcbus_destroy(bus);
	}
	explicit_bzero(request, MOUNT_MANAGER_CE_REQUEST_MAX);
	ipcbus_writer_fini(&args);
	free(request);
	return error;
}
