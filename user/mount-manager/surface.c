/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mount-manager-private.h"
#include<gui/i18n.h>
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
