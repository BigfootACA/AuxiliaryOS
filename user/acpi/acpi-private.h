/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ACPI_PRIVATE_H
#define AUXILIARYOS_USER_ACPI_PRIVATE_H

#include"acpi-table.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

#define ACPI_ENTRY_MAX 64U
#define ACPI_SELECTED_NONE SIZE_MAX

typedef struct acpi_ui acpi_ui;

struct acpi_ui{
	const char*title;
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*status;
	lv_obj_t**items;
	size_t item_count;
	size_t item_capacity;
	size_t selected;
	acpi_table_entry entries[ACPI_ENTRY_MAX];
	size_t count;
	size_t rejected;
	lv_obj_t*dialog;
	lv_obj_t*dialog_path;
	lv_obj_t*dialog_error;
};

extern void acpi_ui_init(acpi_ui*ui);
extern void acpi_ui_destroy(acpi_ui*ui);
extern void acpi_ui_build(lv_obj_t*screen,void*opaque);
/* Lists the entries there are, one row each. */
extern void acpi_ui_show(acpi_ui*ui);
extern int acpi_ui_event(const struct window_event*event,void*opaque);

#endif
