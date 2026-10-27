/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A bounded bridge between an XML view and the shared script backend.
 */

#ifndef AUXILIARYOS_GUI_LVGL_SCRIPT_UI_H
#define AUXILIARYOS_GUI_LVGL_SCRIPT_UI_H

#include<gui/css.h>
#include<gui/lvgl-xml.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>

struct script;
typedef struct aux_lv_script_ui aux_lv_script_ui;

typedef struct aux_lv_script_ui_diag{
	aux_css_diag css;
	aux_lv_xml_diag xml;
}aux_lv_script_ui_diag;

/*
 * Loads one CSS sheet and XML view, then installs ui.find, ui.text, ui.value,
 * ui.checked, ui.visible, ui.enabled, ui.class, ui.focus, ui.on and ui.close on
 * the script's shared sys.call table. The script becomes restricted.
 *
 * XML events are queued, not run in LVGL's event stack. Call
 * aux_lv_script_ui_dispatch() from the app loop before script_step().
 * Every handle becomes unusable after ui.close(); later access returns ENOENT.
 * Close and destroy the bridge before destroying the script engine.
 */
extern aux_lv_script_ui*aux_lv_script_ui_load(
	struct script*script,lv_obj_t*parent,
	const char*xml,size_t xml_length,const char*xml_path,
	const char*css,size_t css_length,const char*css_path,
	aux_lv_script_ui_diag*diag
);
/* Runs at most max_events (capped at the internal bound) queued XML events. */
extern int aux_lv_script_ui_dispatch(aux_lv_script_ui*ui,size_t max_events);
/* Idempotently deletes the view and invalidates all script handles. */
extern int aux_lv_script_ui_close(aux_lv_script_ui*ui);
extern void aux_lv_script_ui_destroy(aux_lv_script_ui*ui);
extern lv_obj_t*aux_lv_script_ui_root(const aux_lv_script_ui*ui);
extern bool aux_lv_script_ui_closed(const aux_lv_script_ui*ui);
extern unsigned aux_lv_script_ui_pending(const aux_lv_script_ui*ui);
extern unsigned aux_lv_script_ui_overflows(const aux_lv_script_ui*ui);
/* True once a script changed the view; reading it clears the request. */
extern bool aux_lv_script_ui_take_redraw(aux_lv_script_ui*ui);

#endif
