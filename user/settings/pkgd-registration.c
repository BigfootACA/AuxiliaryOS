/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <pkgd/builtin.h>
#include <sys/window.h>
#include <aux/permissions.h>

static const struct pkgd_builtin settings = {
	.id = "settings",
	.executable = "/kifs/bin/settings",
	.uid = PKGD_BUILTIN_UID_BASE,
	.groups = { WINDOW_GUI_CLIENT_GID, AUX_HAPTICS_GID, PKGD_BLUETOOTH_GID },
	.ngroups = 3,
};

USER_INITDATA(settings_app, USER_INITDATA_PKGD_APP, &settings);
