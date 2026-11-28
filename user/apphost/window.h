/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef APPHOST_WINDOW_H
#define APPHOST_WINDOW_H

#include<gui/lvgl-app-host.h>
#include<pkgd/manifest.h>

extern int apphost_run_window(
	struct aux_lv_app_host*host,const pkgd_activity*activity
);

#endif
