/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_ACCESSIBILITY_H
#define AUXILIARYOS_GUI_LVGL_ACCESSIBILITY_H

/*
 * A window's semantic tree read off its LVGL objects: buttons, labels,
 * check boxes, switches, sliders, bars and text areas become nodes, so a
 * screen reader hears every LVGL window without the window describing
 * itself. Actions on a node come back as the LVGL events a touch would
 * have made.
 */

#include<stdbool.h>
#include<gui/accessibility.h>
#include<gui/window-client.h>
#include<lvgl.h>

typedef struct aux_lv_accessibility aux_lv_accessibility;

extern aux_lv_accessibility*aux_lv_accessibility_create(const char*title);
extern void aux_lv_accessibility_destroy(aux_lv_accessibility*accessibility);
/* The window changed: the tree is read again once AUX_LV_ACCESSIBILITY_PERIOD_MS has passed. */
extern void aux_lv_accessibility_invalidate(aux_lv_accessibility*accessibility);
/* True while a change waits to be read: the window has to wake for it within the period. */
extern bool aux_lv_accessibility_pending(const aux_lv_accessibility*accessibility);
/* True from an invalidation to the next read: actions are refused, as the tree may no longer hold. */
extern bool aux_lv_accessibility_stale(const aux_lv_accessibility*accessibility);
/* Whether this window has a group that can carry semantic focus actions. */
extern void aux_lv_accessibility_set_focus_available(
	aux_lv_accessibility*accessibility,bool available
);
/* Moves the semantic focus of the window and the LVGL group that shows it. */
extern int aux_lv_accessibility_move_direction(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	gui_accessibility_direction direction,bool wrap
);
extern int aux_lv_accessibility_move_sequence(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	bool forward,bool wrap
);
/* Scrolls the list around the focused control without changing its identity. */
extern int aux_lv_accessibility_scroll_focused(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,int32_t dx,int32_t dy
);
/*
 * Reads the tree off screen when it is due and publishes it through client
 * when it differs from the last one: 1 published, 0 nothing to do, -1 and errno.
 */
extern int aux_lv_accessibility_sync(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,gui_window_client*client,bool force
);
/* Carries out an accessibility action event on the object it names: 1 done, 0 not ours, -1 and errno. */
extern int aux_lv_accessibility_perform(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	const struct window_event*event
);
/* The node an object becomes in the tree, for checks: role, and its name. */
extern bool aux_lv_accessibility_describe(
	lv_obj_t*object,gui_accessibility_role*role,const char**name
);
/* Explicit semantic role metadata; COUNT clears an override. */
extern int aux_lv_set_accessible_role(void*object,gui_accessibility_role role);
extern int aux_lv_clear_accessible_role(void*object);

#define AUX_LV_ACCESSIBILITY_PERIOD_MS 200U

#endif
