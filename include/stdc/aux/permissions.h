/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_PERMISSIONS_H
#define _AUX_PERMISSIONS_H

/* Dedicated groups for the small set of writable system properties. */
#define AUX_DVFS_GID 995U
#define AUX_BACKLIGHT_GID 996U
#define AUX_ACPI_GID 1001U
#define AUX_MOUNT_GID 1002U
#define AUX_INPUT_GID 1004U
#define AUX_SETTINGS_GID 1005U
#define AUX_SYSLOG_GID 1007U
#define AUX_SYSLOG_CONTROL_GID 1008U
#define AUX_CONFIG_READ_GID 1009U
#define AUX_BUS_CONTROL_GID 1010U
#define AUX_CLIPBOARD_CONFIG_GID 1011U
#define AUX_LOG_VIEWER_CONFIG_GID 1012U
#define AUX_TERMINAL_CONFIG_GID 1013U

#endif
