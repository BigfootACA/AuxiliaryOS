/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BUSMGR_UI_H
#define AUXILIARYOS_USER_BUSMGR_UI_H

#include"model.h"
#include<gui/lvgl-app-host.h>

extern void busmgr_ui_init(busmgr_model*model);
extern void busmgr_ui_destroy(void);
extern void busmgr_ui_build(lv_obj_t*screen,void*opaque);
extern int busmgr_ui_event(const struct window_event*event,void*opaque);
extern enum aux_lv_app_back_result busmgr_ui_back(void*opaque);

#endif
