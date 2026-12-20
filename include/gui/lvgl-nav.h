/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Page navigation stack for Material 3 LVGL applications.
 */

#ifndef AUXILIARYOS_GUI_LVGL_NAV_H
#define AUXILIARYOS_GUI_LVGL_NAV_H

#include <lvgl.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct aux_m3_nav aux_m3_nav;
typedef struct aux_m3_nav_page aux_m3_nav_page;

typedef lv_obj_t *(*aux_m3_nav_build_fn)(
	lv_obj_t *container, aux_m3_nav *nav, void *opaque
);
typedef bool (*aux_m3_nav_back_fn)(aux_m3_nav *nav, void *opaque);
typedef void (*aux_m3_nav_lifecycle_fn)(aux_m3_nav *nav, void *opaque);

struct aux_m3_nav_page {
	/* Optional stable route identifier (copied by the stack). */
	const char *id;
	/* Builds the page UI inside container; return value is optional. */
	aux_m3_nav_build_fn build;
	/* Optional hook invoked before popping; return true if consumed. */
	aux_m3_nav_back_fn on_back;
	/* Called when the page becomes the active top page. */
	aux_m3_nav_lifecycle_fn on_enter;
	/* Called when another page covers this one or before pop. */
	aux_m3_nav_lifecycle_fn on_leave;
	/* Called when the entry is permanently removed from the stack. */
	aux_m3_nav_lifecycle_fn destroy;
	void *opaque;
};

extern aux_m3_nav *aux_m3_nav_create(lv_obj_t *parent);
extern void aux_m3_nav_destroy(aux_m3_nav *nav);
extern lv_obj_t *aux_m3_nav_host(const aux_m3_nav *nav);

extern int aux_m3_nav_push(aux_m3_nav *nav, const aux_m3_nav_page *page);
extern bool aux_m3_nav_pop(aux_m3_nav *nav);
extern int aux_m3_nav_replace(aux_m3_nav *nav, const aux_m3_nav_page *page);
extern size_t aux_m3_nav_pop_to_root(aux_m3_nav *nav);

extern size_t aux_m3_nav_depth(const aux_m3_nav *nav);
extern const char *aux_m3_nav_current_id(const aux_m3_nav *nav);
extern void *aux_m3_nav_current_opaque(const aux_m3_nav *nav);
extern lv_obj_t *aux_m3_nav_current_container(const aux_m3_nav *nav);

extern void aux_m3_nav_set_animated(aux_m3_nav *nav, bool animated);
extern bool aux_m3_nav_is_animated(const aux_m3_nav *nav);

/* Rebuilds all stacked page containers in place (e.g. after theme change). */
extern int aux_m3_nav_rebuild(aux_m3_nav *nav);

/* Handles Back for the active navigation stack on display, if any. */
extern bool aux_m3_nav_handle_back(lv_display_t *display);
extern bool aux_m3_nav_active(lv_display_t *display);

#ifdef __cplusplus
}
#endif

#endif
