/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CALCULATOR_SCRIPT_H
#define AUXILIARYOS_USER_CALCULATOR_SCRIPT_H

#include<gui/lvgl-script-ui.h>
#include<lvgl.h>
#include<sys/window.h>
#include"calculator-private.h"

typedef struct calculator_script calculator_script;

struct calculator_script{
	struct script*engine;
	aux_lv_script_ui*ui;
	calculator_keyboard keyboard;
	bool failed;
};

extern void calculator_script_init(calculator_script*app);
extern void calculator_script_build(lv_obj_t*screen,void*opaque);
extern int calculator_script_event(const struct window_event*event,void*opaque);
extern int calculator_script_tick(void*opaque);
extern void calculator_script_cleanup(void*opaque);
extern aux_lv_script_ui*calculator_script_ui(const calculator_script*app);

#endif
