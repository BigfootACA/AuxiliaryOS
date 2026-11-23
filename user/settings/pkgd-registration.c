/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <pkgd/builtin.h>
#include <sys/window.h>
#include <aux/permissions.h>

static const struct pkgd_builtin settings
	__attribute__((section("pkgd_apps"), used, aligned(4))) = {
	.id = "settings",
	.executable = "/kifs/bin/settings",
	.uid = PKGD_BUILTIN_UID_BASE,
	.groups = { WINDOW_GUI_CLIENT_GID, AUX_HAPTICS_GID, PKGD_BLUETOOTH_GID },
	.ngroups = 3,
};
