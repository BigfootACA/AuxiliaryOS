/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A bounded bridge between an XML view and the shared script backend.
 */

#ifndef AUXILIARYOS_GUI_LVGL_SCRIPT_UI_H
#define AUXILIARYOS_GUI_LVGL_SCRIPT_UI_H

#include<gui/css.h>
#include<gui/lvgl-xml.h>
#include<ipcbus.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

struct window_event;
struct script;
struct script_api;
struct script_callback;
typedef struct aux_lv_script_ui aux_lv_script_ui;

#define AUX_LV_SCRIPT_UI_PROPERTY_ALIAS_MAX 64U
#define AUX_LV_SCRIPT_UI_PROPERTY_PATH_MAX 256U
#define AUX_LV_SCRIPT_UI_PROPERTY_NAME_MAX 64U
#define AUX_LV_SCRIPT_UI_PROPERTY_SOURCE_MAX 8U

/* A host-owned, exact property allowlist entry.  Scripts only see alias. */
typedef struct aux_lv_script_ui_property_source{
	const char*alias;
	const char*path;
	const char*name;
	enum aux_lv_xml_subject_type type;
	uid_t writer_uid;
	bool check_writer;
}aux_lv_script_ui_property_source;
/*
 * Application APIs a host adds to the bridge. The scripts reach them through
 * the same sys.call table as the ui.* calls, so a host can offer a package
 * the few operations it needs without widening the whole script backend.
 * The host keeps the table and the data; the bridge only calls them.
 */
typedef struct aux_lv_script_ui_apis{
	const struct script_api*apis;
	size_t count;
	void*data;
}aux_lv_script_ui_apis;

typedef struct aux_lv_script_ui_diag{
	aux_css_diag css;
	aux_lv_xml_diag xml;
}aux_lv_script_ui_diag;
typedef void(*aux_lv_script_ui_finalized_fn)(void*opaque);
typedef void(*aux_lv_script_ui_wake_fn)(void*opaque);
/* Reads a file of the package into memory the bridge frees; -1 with errno when it cannot. */
typedef int(*aux_lv_script_ui_read_fn)(
	void*opaque,const char*path,size_t limit,void**data,size_t*length
);

/*
 * Loads one CSS sheet and XML view, then installs the ui.* and nav.* calls on
 * the script's shared sys.call table. The script becomes restricted. The view
 * keeps what scripts register on it (listeners, dialogs, lists, shortcuts),
 * whether or not the script keeps the value a call returned.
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
/* Replace the host allowlist after all previous bindings have been removed. */
extern int aux_lv_script_ui_set_property_sources(
	aux_lv_script_ui*ui,
	const aux_lv_script_ui_property_source*sources,size_t count
);
extern int aux_lv_script_ui_set_finalized_observer(
	aux_lv_script_ui*ui,aux_lv_script_ui_finalized_fn callback,void*opaque
);
/* Bind one display-only XML subject to an allowlisted property alias. */
extern int aux_lv_script_ui_bind_property(
	aux_lv_script_ui*ui,const char*subject,const char*alias
);
/* Remove one display-only binding and release its source watch. */
extern int aux_lv_script_ui_unbind_property(
	aux_lv_script_ui*ui,const char*subject
);
/*
 * The same, with application APIs of the host installed next to the ui.*
 * ones. The host APIs are looked up after the ui.* ones, so a host cannot
 * shadow them. The host keeps the table alive until the bridge is destroyed.
 */
extern aux_lv_script_ui*aux_lv_script_ui_load_with_apis(
	struct script*script,lv_obj_t*parent,
	const char*xml,size_t xml_length,const char*xml_path,
	const char*css,size_t css_length,const char*css_path,
	const aux_lv_script_ui_apis*host,
	aux_lv_script_ui_diag*diag
);
/*
 * The same, without a view: the application APIs of the host are installed
 * on the script, and the ui.* ones answer that there is nothing to show.
 * An application that runs where no display is uses this.
 */
extern aux_lv_script_ui*aux_lv_script_ui_load_apis(
	struct script*script,const aux_lv_script_ui_apis*host,
	aux_lv_script_ui_diag*diag
);
/* The data the host gave the bridge for its own application APIs. */
extern void*aux_lv_script_ui_host_data(const aux_lv_script_ui*ui);
/* Runs at most max_events (capped at the internal bound) queued XML events. */
extern int aux_lv_script_ui_dispatch(aux_lv_script_ui*ui,size_t max_events);
/* Called on the UI thread whenever there is something for the next dispatch. */
extern void aux_lv_script_ui_set_wake(
	aux_lv_script_ui*ui,aux_lv_script_ui_wake_fn wake,void*opaque
);
/* Where ui.image finds the files a script names. */
extern void aux_lv_script_ui_set_reader(
	aux_lv_script_ui*ui,aux_lv_script_ui_read_fn read,void*opaque
);
/*
 * Offers a key event (an evdev code and value) to ui.shortcut and ui.keys.
 * True means that the focused widget must not see it.
 */
extern bool aux_lv_script_ui_key(aux_lv_script_ui*ui,uint32_t code,int32_t value);
/*
 * Offers a window's key and touch events to the script before LVGL gets them,
 * with the same answer. Events nothing in the script listens for cost nothing.
 */
extern bool aux_lv_script_ui_input(aux_lv_script_ui*ui,const struct window_event*event);
/* True while a dialog, progress or sheet of the script is open. */
extern bool aux_lv_script_ui_modal(const aux_lv_script_ui*ui);
/* Releases held keys and modifiers, after the window lost the keyboard. */
extern void aux_lv_script_ui_keys_reset(aux_lv_script_ui*ui);
/* Goes back one page of nav; false when the first one shows. */
extern bool aux_lv_script_ui_back(aux_lv_script_ui*ui);
/* Idempotently deletes the view and invalidates all script handles. */
extern int aux_lv_script_ui_close(aux_lv_script_ui*ui);
extern void aux_lv_script_ui_destroy(aux_lv_script_ui*ui);
/* Finds a live named widget for a native host event bridge. */
extern lv_obj_t*aux_lv_script_ui_find(const aux_lv_script_ui*ui,const char*name);
extern lv_obj_t*aux_lv_script_ui_root(const aux_lv_script_ui*ui);
extern bool aux_lv_script_ui_closed(const aux_lv_script_ui*ui);
extern unsigned aux_lv_script_ui_pending(const aux_lv_script_ui*ui);
extern unsigned aux_lv_script_ui_overflows(const aux_lv_script_ui*ui);
extern unsigned aux_lv_script_ui_property_bindings(const aux_lv_script_ui*ui);
/* True once a script changed the view; reading it clears the request. */
extern bool aux_lv_script_ui_take_redraw(aux_lv_script_ui*ui);
/* Helpers for apphost native extension libraries. */
extern aux_lv_xml_doc *aux_lv_script_ui_doc(const aux_lv_script_ui *ui);
extern lv_obj_t *aux_lv_script_ui_find_widget(
	const aux_lv_script_ui *ui, const char *name
);
extern void aux_lv_script_ui_request_redraw(aux_lv_script_ui *ui);
extern int aux_lv_script_ui_emit(
	aux_lv_script_ui *ui, const char *callback,
	const char *target_name, const char *trigger, const char *user_data
);
/* Queue a structured event payload for a named listener on the UI thread. */
extern int aux_lv_script_ui_emit_payload(
	aux_lv_script_ui *ui, const char *callback, const char *trigger,
	ipcbus_value *payload
);
/* Whether a named listener is registered; ui.on wakes the host. */
extern bool aux_lv_script_ui_listens(const aux_lv_script_ui *ui, const char *callback);
extern int aux_lv_script_ui_queue_callback(
	aux_lv_script_ui *ui, struct script_callback *callback,
	const char *trigger, ipcbus_value *payload
);

#endif
