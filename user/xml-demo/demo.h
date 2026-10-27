/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_XML_DEMO_H
#define AUXILIARYOS_USER_XML_DEMO_H

#include<gui/lvgl-script-ui.h>
#include<lvgl.h>

typedef struct xml_demo xml_demo;

struct xml_demo{
	struct script*script;
	aux_lv_script_ui*ui;
	bool failed;
};

extern void xml_demo_init(xml_demo*demo);
/* Loads the embedded document and script; an app host build callback. */
extern void xml_demo_build(lv_obj_t*screen,void*opaque);
/* Dispatches XML events, runs script work and invalidates changed widgets. */
extern int xml_demo_tick(void*opaque);
extern void xml_demo_cleanup(void*opaque);
extern aux_lv_script_ui*xml_demo_ui(const xml_demo*demo);

#endif
