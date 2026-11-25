/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FORM_FACTOR_H
#define AUXILIARYOS_GUI_FORM_FACTOR_H

#include <gui/shell-prefs.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum gui_size_class{
	GUI_SIZE_CLASS_COMPACT,
	GUI_SIZE_CLASS_MEDIUM,
	GUI_SIZE_CLASS_EXPANDED,
}gui_size_class;

typedef struct gui_layout_metrics{
	uint32_t width_dp;
	uint32_t height_dp;
	gui_size_class width_class;
	gui_size_class height_class;
}gui_layout_metrics;

extern int gui_layout_measure(
	uint32_t width,uint32_t height,uint32_t dpi,
	gui_layout_metrics*metrics
);
extern const char*gui_size_class_name(gui_size_class size_class);
extern int gui_size_class_parse(const char*name,gui_size_class*size_class);

#endif
