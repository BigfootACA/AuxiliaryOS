/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FORM_FACTOR_H
#define AUXILIARYOS_GUI_FORM_FACTOR_H

#include <gui/geometry.h>
#include <gui/shell-prefs.h>
#include <ipcbus-value.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct gui_window_caps gui_window_caps;

/* A 7-inch panel is the generic boundary between a large phone and a tablet. */
#define GUI_FORM_FACTOR_TABLET_MIN_MM 170U

typedef enum gui_form_factor{
	GUI_FORM_FACTOR_PHONE,
	GUI_FORM_FACTOR_TABLET,
	GUI_FORM_FACTOR_DESKTOP,
	GUI_FORM_FACTOR_TV,
}gui_form_factor;

typedef enum gui_fold_posture{
	GUI_FOLD_UNKNOWN,
	GUI_FOLD_CLOSED,
	GUI_FOLD_TABLETOP,
	GUI_FOLD_FLAT,
	GUI_FOLD_BOOK,
}gui_fold_posture;

typedef enum gui_size_class{
	GUI_SIZE_CLASS_COMPACT,
	GUI_SIZE_CLASS_MEDIUM,
	GUI_SIZE_CLASS_EXPANDED,
}gui_size_class;

typedef struct gui_display_info{
	uint32_t width;
	uint32_t height;
	uint32_t width_mm;
	uint32_t height_mm;
	uint32_t dpi;
	uint32_t firmware_form_factor;
	bool physical_size;
	bool touch;
	bool stylus;
	bool keyboard;
	/* A mouse or a touchpad. */
	bool pointer;
	/* A keyboard docks this output's chassis. */
	bool keyboard_dock;
	gui_fold_posture posture;
}gui_display_info;
typedef struct gui_layout_metrics{
	uint32_t width_dp;
	uint32_t height_dp;
	gui_size_class width_class;
	gui_size_class height_class;
}gui_layout_metrics;

typedef struct gui_form_factor_policy{
	gui_form_factor factor;
	bool touch_first;
	bool landscape;
	bool split;
	bool floating;
	bool decorations;
	bool one_handed;
	bool stylus;
	uint32_t minimum_split_pane_dp;
}gui_form_factor_policy;

extern gui_form_factor gui_form_factor_select(
	shell_prefs_mode mode,const gui_display_info*display
);
extern void gui_form_factor_policy_init(
	gui_form_factor_policy*policy,gui_form_factor factor
);
extern int gui_form_factor_display_info(
	gui_display_info*display,const gui_window_caps*caps
);
extern int gui_layout_measure(
	uint32_t width,uint32_t height,uint32_t dpi,
	gui_layout_metrics*metrics
);
extern const char*gui_form_factor_name(gui_form_factor factor);
extern const char*gui_size_class_name(gui_size_class size_class);
extern int gui_size_class_parse(const char*name,gui_size_class*size_class);
extern const char*gui_fold_posture_name(gui_fold_posture posture);
extern gui_fold_posture gui_fold_posture_read(ipcbus_view sample);
extern gui_fold_posture gui_fold_selection(
	gui_fold_posture previous,gui_fold_posture posture
);
extern bool gui_fold_posture_adjacent(
	gui_fold_posture first,gui_fold_posture second
);
extern bool gui_tabletop_regions(const gui_rect*work,uint32_t height,
	uint32_t gap,gui_rect regions[2]);

#endif
