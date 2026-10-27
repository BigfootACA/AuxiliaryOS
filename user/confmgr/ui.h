/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CONFMGR_UI_H
#define AUXILIARYOS_USER_CONFMGR_UI_H

#include<gui/lvgl-app-host.h>
#include<lvgl.h>
#include<sys/window.h>

extern int confmgr_ui_init(unsigned output);
extern void confmgr_ui_destroy(void);
extern void confmgr_presented(uint64_t frame,void*opaque);
extern void confmgr_build(lv_obj_t*screen,void*opaque);
extern int confmgr_event(const struct window_event*event,void*opaque);
extern enum aux_lv_app_back_result confmgr_back_step(void*opaque);

#endif
