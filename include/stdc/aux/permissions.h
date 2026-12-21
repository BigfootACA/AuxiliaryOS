/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_PERMISSIONS_H
#define _AUX_PERMISSIONS_H

/* Dedicated groups for the small set of writable system properties. */
#define AUX_DVFS_GID 995
#define AUX_BACKLIGHT_GID 996
#define AUX_ACPI_GID 1001
#define AUX_MOUNT_GID 1002
#define AUX_INPUT_GID 1004
#define AUX_SETTINGS_GID 1005
#define AUX_EFI_EXEC_GID 1006
#define AUX_SYSLOG_GID 1007
#define AUX_SYSLOG_CONTROL_GID 1008
#define AUX_CONFIG_READ_GID 1009
#define AUX_BUS_CONTROL_GID 1010
#define AUX_CLIPBOARD_CONFIG_GID 1011
#define AUX_LOG_VIEWER_CONFIG_GID 1012
#define AUX_TERMINAL_CONFIG_GID 1013
#define AUX_KEXEC_GID 1014
#define AUX_EFI_BOOT_GID 900
#define AUX_HAPTICS_GID 1016

#endif
