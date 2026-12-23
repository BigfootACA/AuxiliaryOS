/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_SURFACE_H
#define AUXILIARYOS_USER_FILE_MANAGER_SURFACE_H

#include <gui/file-manager.h>
#include <lvgl.h>
#include <stdbool.h>
#include <stddef.h>

/* Shared presentation used by the native and XML file-manager surfaces. */
extern const char *gui_file_manager_entry_icon(
	const gui_file_manager_entry *entry
);
extern void gui_file_manager_entry_details(
	const gui_file_manager_entry *entry, char *text, size_t length
);
extern lv_obj_t *gui_file_manager_entry_row(
	lv_obj_t *parent, const gui_file_manager_entry *entry
);
extern int gui_file_manager_entry_bind_row(
	lv_obj_t *row, const gui_file_manager_entry *entry, bool selected
);

/* Shared selection semantics used by the C model and the XML bridge. */
extern int gui_file_manager_surface_select(
	bool *selected, size_t count, size_t *selected_count,
	size_t *anchor, size_t *cursor, size_t index,
	gui_file_manager_selection_mode mode
);
extern int gui_file_manager_surface_select_all(
	bool *selected, size_t count, size_t *selected_count,
	size_t *anchor, size_t *cursor
);

#endif
