/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_GUI_LVGL_MATERIAL_PRIVATE_H
#define AUXILIARYOS_USER_GUI_LVGL_MATERIAL_PRIVATE_H

#include<gui/lvgl-material.h>
#include<lvgl.h>

/*
 * Styles the theme keeps for the component helpers. They are rebuilt in place
 * when the theme is initialised again, so objects that hold them follow a
 * change of the light or dark preference.
 */
typedef struct aux_m3_styles{
	lv_style_t screen;
	lv_style_t plain;
	lv_style_t scrollbar;
	lv_style_t pressed;
	lv_style_t state_layer;
	lv_style_t state_layer_primary;
	lv_style_t focus_ring;
	lv_style_t focus_ring_inset;
	lv_style_t button;
	lv_style_t button_checked;
	lv_style_t button_disabled;
	lv_style_t button_disabled_clear;
	lv_style_t button_tonal;
	lv_style_t button_outlined;
	lv_style_t button_text;
	lv_style_t button_elevated;
	lv_style_t button_icon;
	lv_style_t button_error;
	lv_style_t card_filled;
	lv_style_t card_outlined;
	lv_style_t card_elevated;
	lv_style_t switch_main;
	lv_style_t switch_main_checked;
	lv_style_t switch_indicator;
	lv_style_t switch_knob;
	lv_style_t switch_knob_checked;
	lv_style_t track;
	lv_style_t track_indicator;
	lv_style_t slider_knob;
	lv_style_t checkbox;
	lv_style_t checkbox_box;
	lv_style_t checkbox_box_checked;
	lv_style_t field;
	lv_style_t field_focused;
	lv_style_t field_placeholder;
	lv_style_t field_cursor;
	lv_style_t text_selected;
	lv_style_t menu_surface;
	lv_style_t menu_selected;
	lv_style_t tab_bar;
	lv_style_t tab_button;
	lv_style_t tab_button_checked;
	lv_style_t list;
	lv_style_t list_button;
	lv_style_t list_text;
	lv_style_t dialog;
	lv_style_t dialog_content;
	lv_style_t scrim;
	lv_style_t chart;
	lv_style_t table;
	lv_style_t table_cell;
	lv_style_t keyboard;
	lv_style_t matrix;
	lv_style_t key;
	lv_style_t key_checked;
	lv_style_t arc;
	lv_style_t arc_indicator;
	lv_style_t roller;
	lv_style_t app_bar;
	lv_style_t group;
	lv_style_t item;
	lv_style_t item_selected;
	lv_style_t section;
	lv_style_t divider;
	lv_style_t chip;
	lv_style_t chip_checked;
	lv_style_t drawer;
	lv_style_t drawer_item;
	lv_style_t drawer_item_selected;
	lv_style_t text_variant;
}aux_m3_styles;

extern const aux_m3_styles*aux_m3_styles_get(void);
extern void aux_m3_app_bar_refresh_theme(void);
extern void aux_m3_overlays_refresh_theme(void);
extern void aux_m3_styles_rebuild_fonts(void);

#endif
