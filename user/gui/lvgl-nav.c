/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/lvgl-nav.h>
#include <gui/lvgl-material.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define AUX_M3_NAV_MAX_DEPTH 32U
#define AUX_M3_NAV_ANIM_MS 180U

typedef struct aux_m3_nav_entry {
	char *id;
	aux_m3_nav_build_fn build;
	aux_m3_nav_back_fn on_back;
	aux_m3_nav_lifecycle_fn on_enter;
	aux_m3_nav_lifecycle_fn on_leave;
	aux_m3_nav_lifecycle_fn destroy;
	void *opaque;
	lv_obj_t *container;
} aux_m3_nav_entry;

struct aux_m3_nav {
	lv_obj_t *host;
	lv_display_t *display;
	aux_m3_nav_entry entries[AUX_M3_NAV_MAX_DEPTH];
	size_t depth;
	bool animated;
	bool destroying;
	aux_m3_nav *next;
};

static aux_m3_nav *aux_m3_nav_list;

static void aux_m3_nav_unlink(aux_m3_nav *nav)
{
	aux_m3_nav **slot = &aux_m3_nav_list;

	while (*slot) {
		if (*slot == nav) {
			*slot = nav->next;
			nav->next = NULL;
			return;
		}
		slot = &(*slot)->next;
	}
}

static lv_obj_t *aux_m3_nav_make_container(lv_obj_t *host)
{
	lv_obj_t *box = lv_obj_create(host);

	if (!box)
		return NULL;
	lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
	lv_obj_set_pos(box, 0, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_radius(box, 0, 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(box, aux_m3_scheme_current()->surface, 0);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	return box;
}

static void aux_m3_nav_anim_x_cb(void *var, int32_t value)
{
	lv_obj_t *obj = var;

	if (obj && lv_obj_is_valid(obj))
		lv_obj_set_style_translate_x(obj, value, 0);
}

static void aux_m3_nav_anim_opa_cb(void *var, int32_t value)
{
	lv_obj_t *obj = var;

	if (obj && lv_obj_is_valid(obj))
		lv_obj_set_style_opa(obj, (lv_opa_t)value, 0);
}

static void aux_m3_nav_pop_anim_done(lv_anim_t *anim)
{
	lv_obj_t *obj = anim ? anim->var : NULL;

	if (obj && lv_obj_is_valid(obj))
		lv_obj_delete(obj);
}

static int32_t aux_m3_nav_slide_distance(const aux_m3_nav *nav)
{
	int32_t w = 0;

	if (!nav || !nav->host)
		return 0;
	w = lv_obj_get_width(nav->host);
	if (w <= 0 && nav->display)
		w = lv_display_get_horizontal_resolution(nav->display);
	return w > 0 ? w / 4 : 0;
}

static void aux_m3_nav_animate_in(const aux_m3_nav *nav, lv_obj_t *box)
{
	int32_t dist;
	lv_anim_t a;

	if (!nav || !nav->animated || !box)
		return;
	dist = aux_m3_nav_slide_distance(nav);
	if (dist <= 0)
		return;
	lv_obj_set_style_translate_x(box, dist, 0);
	lv_obj_set_style_opa(box, LV_OPA_40, 0);

	lv_anim_init(&a);
	lv_anim_set_var(&a, box);
	lv_anim_set_values(&a, dist, 0);
	lv_anim_set_duration(&a, AUX_M3_NAV_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_exec_cb(&a, aux_m3_nav_anim_x_cb);
	lv_anim_start(&a);

	lv_anim_init(&a);
	lv_anim_set_var(&a, box);
	lv_anim_set_values(&a, LV_OPA_40, LV_OPA_COVER);
	lv_anim_set_duration(&a, AUX_M3_NAV_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_exec_cb(&a, aux_m3_nav_anim_opa_cb);
	lv_anim_start(&a);
}

static void aux_m3_nav_animate_out_and_delete(
	const aux_m3_nav *nav, lv_obj_t *box
)
{
	int32_t dist;
	lv_anim_t a;

	if (!box || !lv_obj_is_valid(box))
		return;
	if (!nav || !nav->animated) {
		lv_obj_delete(box);
		return;
	}
	dist = aux_m3_nav_slide_distance(nav);
	if (dist <= 0) {
		lv_obj_delete(box);
		return;
	}
	lv_anim_delete(box, NULL);
	lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_move_foreground(box);

	lv_anim_init(&a);
	lv_anim_set_var(&a, box);
	lv_anim_set_values(&a, 0, dist);
	lv_anim_set_duration(&a, AUX_M3_NAV_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_set_exec_cb(&a, aux_m3_nav_anim_x_cb);
	lv_anim_set_completed_cb(&a, aux_m3_nav_pop_anim_done);
	lv_anim_start(&a);

	lv_anim_init(&a);
	lv_anim_set_var(&a, box);
	lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
	lv_anim_set_duration(&a, AUX_M3_NAV_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_set_exec_cb(&a, aux_m3_nav_anim_opa_cb);
	lv_anim_start(&a);
}

static void aux_m3_nav_entry_cleanup(
	aux_m3_nav *nav, aux_m3_nav_entry *entry, bool delete_obj
)
{
	if (entry->destroy)
		entry->destroy(nav, entry->opaque);
	free(entry->id);
	entry->id = NULL;
	if (delete_obj && entry->container && lv_obj_is_valid(entry->container)) {
		lv_anim_delete(entry->container, NULL);
		lv_obj_delete(entry->container);
	}
	entry->container = NULL;
}

static void aux_m3_nav_host_deleted(lv_event_t *event)
{
	aux_m3_nav *nav = lv_event_get_user_data(event);

	if (!nav || nav->destroying)
		return;
	nav->destroying = true;
	nav->host = NULL;
	aux_m3_nav_unlink(nav);
	while (nav->depth > 0) {
		aux_m3_nav_entry *top = &nav->entries[--nav->depth];

		aux_m3_nav_entry_cleanup(nav, top, false);
	}
	free(nav);
}

aux_m3_nav *aux_m3_nav_create(lv_obj_t *parent)
{
	aux_m3_nav *nav;
	lv_obj_t *host;

	if (!parent) {
		errno = EINVAL;
		return NULL;
	}
	nav = calloc(1, sizeof(*nav));
	if (!nav)
		return NULL;
	host = lv_obj_create(parent);
	if (!host) {
		free(nav);
		errno = ENOMEM;
		return NULL;
	}
	lv_obj_set_size(host, LV_PCT(100), LV_PCT(100));
	lv_obj_set_flex_grow(host, 1);
	lv_obj_set_style_pad_all(host, 0, 0);
	lv_obj_set_style_border_width(host, 0, 0);
	lv_obj_set_style_radius(host, 0, 0);
	lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
	lv_obj_clear_flag(host, LV_OBJ_FLAG_SCROLLABLE);

	nav->host = host;
	nav->display = lv_obj_get_display(parent);
	nav->animated = true;
	nav->next = aux_m3_nav_list;
	aux_m3_nav_list = nav;
	lv_obj_add_event_cb(host, aux_m3_nav_host_deleted,
			    LV_EVENT_DELETE, nav);
	return nav;
}

void aux_m3_nav_destroy(aux_m3_nav *nav)
{
	lv_obj_t *host;

	if (!nav || nav->destroying)
		return;
	nav->destroying = true;
	aux_m3_nav_unlink(nav);
	while (nav->depth > 0) {
		aux_m3_nav_entry *top = &nav->entries[--nav->depth];

		aux_m3_nav_entry_cleanup(nav, top, true);
	}
	host = nav->host;
	nav->host = NULL;
	if (host && lv_obj_is_valid(host))
		lv_obj_delete(host);
	free(nav);
}

lv_obj_t *aux_m3_nav_host(const aux_m3_nav *nav)
{
	return nav ? nav->host : NULL;
}

int aux_m3_nav_push(aux_m3_nav *nav, const aux_m3_nav_page *page)
{
	aux_m3_nav_entry *prev = NULL;
	aux_m3_nav_entry *entry;
	lv_obj_t *box;
	char *id_copy = NULL;

	if (!nav || !nav->host || !page || !page->build) {
		errno = EINVAL;
		return -1;
	}
	if (nav->depth >= AUX_M3_NAV_MAX_DEPTH) {
		errno = ENOSPC;
		return -1;
	}
	if (page->id) {
		id_copy = strdup(page->id);
		if (!id_copy)
			return -1;
	}
	box = aux_m3_nav_make_container(nav->host);
	if (!box) {
		free(id_copy);
		errno = ENOMEM;
		return -1;
	}
	if (nav->depth > 0)
		prev = &nav->entries[nav->depth - 1];

	entry = &nav->entries[nav->depth++];
	*entry = (aux_m3_nav_entry){
		.id = id_copy,
		.build = page->build,
		.on_back = page->on_back,
		.on_enter = page->on_enter,
		.on_leave = page->on_leave,
		.destroy = page->destroy,
		.opaque = page->opaque,
		.container = box,
	};

	if (prev) {
		if (prev->on_leave)
			prev->on_leave(nav, prev->opaque);
		if (prev->container && lv_obj_is_valid(prev->container)) {
			lv_anim_delete(prev->container, NULL);
			lv_obj_set_style_translate_x(prev->container, 0, 0);
			lv_obj_set_style_opa(prev->container, LV_OPA_COVER, 0);
			lv_obj_add_flag(prev->container, LV_OBJ_FLAG_HIDDEN);
		}
	}

	(void)entry->build(box, nav, entry->opaque);
	if (prev)
		aux_m3_nav_animate_in(nav, box);
	if (entry->on_enter)
		entry->on_enter(nav, entry->opaque);
	return 0;
}

bool aux_m3_nav_pop(aux_m3_nav *nav)
{
	aux_m3_nav_entry top;
	aux_m3_nav_entry *prev;

	if (!nav || nav->depth == 0)
		return false;
	top = nav->entries[nav->depth - 1];
	if (top.on_back && top.on_back(nav, top.opaque))
		return true;
	if (nav->depth <= 1)
		return false;

	if (top.on_leave)
		top.on_leave(nav, top.opaque);
	nav->depth--;
	prev = &nav->entries[nav->depth - 1];

	if (prev->container && lv_obj_is_valid(prev->container)) {
		lv_anim_delete(prev->container, NULL);
		lv_obj_set_style_translate_x(prev->container, 0, 0);
		lv_obj_set_style_opa(prev->container, LV_OPA_COVER, 0);
		lv_obj_clear_flag(prev->container, LV_OBJ_FLAG_HIDDEN);
	}
	aux_m3_nav_animate_out_and_delete(nav, top.container);
	top.container = NULL;
	aux_m3_nav_entry_cleanup(nav, &top, false);
	if (prev->on_enter)
		prev->on_enter(nav, prev->opaque);
	return true;
}

int aux_m3_nav_replace(aux_m3_nav *nav, const aux_m3_nav_page *page)
{
	aux_m3_nav_entry old;
	aux_m3_nav_entry *entry;
	lv_obj_t *box;
	char *id_copy = NULL;

	if (!nav || !nav->host || !page || !page->build) {
		errno = EINVAL;
		return -1;
	}
	if (nav->depth == 0)
		return aux_m3_nav_push(nav, page);

	if (page->id) {
		id_copy = strdup(page->id);
		if (!id_copy)
			return -1;
	}
	box = aux_m3_nav_make_container(nav->host);
	if (!box) {
		free(id_copy);
		errno = ENOMEM;
		return -1;
	}
	old = nav->entries[nav->depth - 1];
	if (old.on_leave)
		old.on_leave(nav, old.opaque);

	entry = &nav->entries[nav->depth - 1];
	*entry = (aux_m3_nav_entry){
		.id = id_copy,
		.build = page->build,
		.on_back = page->on_back,
		.on_enter = page->on_enter,
		.on_leave = page->on_leave,
		.destroy = page->destroy,
		.opaque = page->opaque,
		.container = box,
	};
	(void)entry->build(box, nav, entry->opaque);
	aux_m3_nav_entry_cleanup(nav, &old, true);
	if (entry->on_enter)
		entry->on_enter(nav, entry->opaque);
	return 0;
}

size_t aux_m3_nav_pop_to_root(aux_m3_nav *nav)
{
	size_t popped = 0;

	if (!nav || nav->depth <= 1)
		return 0;
	while (nav->depth > 1) {
		aux_m3_nav_entry top = nav->entries[--nav->depth];

		if (top.on_leave)
			top.on_leave(nav, top.opaque);
		aux_m3_nav_entry_cleanup(nav, &top, true);
		popped++;
	}
	if (nav->depth == 1) {
		aux_m3_nav_entry *root = &nav->entries[0];

		if (root->container && lv_obj_is_valid(root->container)) {
			lv_anim_delete(root->container, NULL);
			lv_obj_set_style_translate_x(root->container, 0, 0);
			lv_obj_set_style_opa(root->container, LV_OPA_COVER, 0);
			lv_obj_clear_flag(root->container, LV_OBJ_FLAG_HIDDEN);
		}
		if (root->on_enter)
			root->on_enter(nav, root->opaque);
	}
	return popped;
}

size_t aux_m3_nav_depth(const aux_m3_nav *nav)
{
	return nav ? nav->depth : 0;
}

const char *aux_m3_nav_current_id(const aux_m3_nav *nav)
{
	if (!nav || nav->depth == 0)
		return NULL;
	return nav->entries[nav->depth - 1].id;
}

void *aux_m3_nav_current_opaque(const aux_m3_nav *nav)
{
	if (!nav || nav->depth == 0)
		return NULL;
	return nav->entries[nav->depth - 1].opaque;
}

lv_obj_t *aux_m3_nav_current_container(const aux_m3_nav *nav)
{
	if (!nav || nav->depth == 0)
		return NULL;
	return nav->entries[nav->depth - 1].container;
}

void aux_m3_nav_set_animated(aux_m3_nav *nav, bool animated)
{
	if (nav)
		nav->animated = animated;
}

bool aux_m3_nav_is_animated(const aux_m3_nav *nav)
{
	return nav ? nav->animated : false;
}

int aux_m3_nav_rebuild(aux_m3_nav *nav)
{
	if (!nav || !nav->host) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < nav->depth; i++) {
		aux_m3_nav_entry *entry = &nav->entries[i];
		lv_obj_t *box;

		if (entry->container && lv_obj_is_valid(entry->container)) {
			lv_anim_delete(entry->container, NULL);
			lv_obj_delete(entry->container);
		}
		box = aux_m3_nav_make_container(nav->host);
		if (!box) {
			entry->container = NULL;
			errno = ENOMEM;
			return -1;
		}
		entry->container = box;
		if (i + 1 < nav->depth)
			lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
		(void)entry->build(box, nav, entry->opaque);
	}
	return 0;
}

bool aux_m3_nav_handle_back(lv_display_t *display)
{
	if (!display)
		display = lv_display_get_default();
	if (!display)
		return false;
	for (aux_m3_nav *nav = aux_m3_nav_list; nav; nav = nav->next) {
		if (nav->display != display || !nav->host ||
		    lv_obj_has_flag(nav->host, LV_OBJ_FLAG_HIDDEN))
			continue;
		if (aux_m3_nav_pop(nav))
			return true;
	}
	return false;
}

bool aux_m3_nav_active(lv_display_t *display)
{
	if (!display)
		display = lv_display_get_default();
	if (!display)
		return false;
	for (aux_m3_nav *nav = aux_m3_nav_list; nav; nav = nav->next) {
		if (nav->display == display && nav->host &&
		    !lv_obj_has_flag(nav->host, LV_OBJ_FLAG_HIDDEN) &&
		    nav->depth > 0)
			return true;
	}
	return false;
}
