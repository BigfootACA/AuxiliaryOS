/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/file-manager.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<lvgl.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<strings.h>
#include<time.h>

#define FILES_ICON_LINK "\xEF\x83\x81"
#define FILES_ICON_TEXT "\xEF\x85\x9C"
#define FILES_ICON_ARCHIVE "\xEF\x87\x86"

static bool entry_has_suffix(const char *name, const char *const *suffixes)
{
	size_t length = strlen(name);

	for (; *suffixes; suffixes++) {
		size_t suffix = strlen(*suffixes);

		if (length > suffix && !strcasecmp(name + length - suffix, *suffixes))
			return true;
	}
	return false;
}

const char *gui_file_manager_entry_icon(const gui_file_manager_entry *entry)
{
	static const char *const images[] = {
		".png", ".jpg", ".jpeg", ".gif", ".bmp", ".svg", ".webp", NULL
	};
	static const char *const audio[] = {
		".mp3", ".wav", ".ogg", ".flac", ".opus", NULL
	};
	static const char *const video[] = {
		".mp4", ".mkv", ".webm", ".avi", ".mov", NULL
	};
	static const char *const archives[] = {
		".zip", ".tar", ".gz", ".xz", ".zst", ".cpio", ".img", NULL
	};
	static const char *const text[] = {
		".txt", ".md", ".c", ".h", ".log", ".conf", ".json", ".dts", ".sh",
		NULL
	};

	if (!entry)
		return LV_SYMBOL_FILE;
	switch (entry->type) {
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:
		return LV_SYMBOL_DIRECTORY;
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:
		return FILES_ICON_LINK;
	case GUI_FILE_MANAGER_ENTRY_DEVICE:
		return LV_SYMBOL_DRIVE;
	case GUI_FILE_MANAGER_ENTRY_FIFO:
	case GUI_FILE_MANAGER_ENTRY_SOCKET:
		return LV_SYMBOL_SHUFFLE;
	default:
		break;
	}
	if (entry_has_suffix(entry->name, images))
		return LV_SYMBOL_IMAGE;
	if (entry_has_suffix(entry->name, audio))
		return LV_SYMBOL_AUDIO;
	if (entry_has_suffix(entry->name, video))
		return LV_SYMBOL_VIDEO;
	if (entry_has_suffix(entry->name, archives))
		return FILES_ICON_ARCHIVE;
	if (entry_has_suffix(entry->name, text))
		return FILES_ICON_TEXT;
	return LV_SYMBOL_FILE;
}

static void entry_size_text(uint64_t size, char *text, size_t length)
{
	static const char *const units[] = {"KB", "MB", "GB", "TB"};
	uint64_t tenths = size * 10U / 1024U;
	unsigned unit = 0;

	if (size < 1024U) {
		snprintf(text, length, "%llu B", (unsigned long long)size);
		return;
	}
	while (tenths >= 10240U && unit + 1U < sizeof(units) / sizeof(*units))
		tenths /= 1024U, unit++;
	snprintf(text, length, "%llu.%llu %s",
		 (unsigned long long)(tenths / 10U),
		 (unsigned long long)(tenths % 10U), units[unit]);
}

void gui_file_manager_entry_details(const gui_file_manager_entry *entry,
	char *text, size_t length)
{
	char size[32], date[32] = "";
	time_t modified;
	struct tm local;

	if (!entry || !text || !length)
		return;
	modified = (time_t)entry->modified;
	if (localtime_r(&modified, &local))
		(void)strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
	if (entry->type == GUI_FILE_MANAGER_ENTRY_FILE) {
		entry_size_text(entry->size, size, sizeof(size));
		snprintf(text, length, "%s  %s", size, date);
	} else {
		snprintf(text, length, "%s", date);
	}
}

lv_obj_t *gui_file_manager_entry_row(lv_obj_t *parent,
	const gui_file_manager_entry *entry)
{
	char details[64];
	char accessible[GUI_FILE_MANAGER_NAME_MAX + sizeof(details) + 2U];
	lv_obj_t *row;

	if (!parent || !entry)
		return NULL;
	gui_file_manager_entry_details(entry, details, sizeof(details));
	row = aux_m3_list_item(parent, gui_file_manager_entry_icon(entry),
			       entry->name, details);
	if (!row)
		return NULL;
	snprintf(accessible, sizeof(accessible), "%s %s", entry->name, details);
	(void)aux_lv_set_accessible_name(row, accessible);
	return row;
}

int gui_file_manager_entry_bind_row(
	lv_obj_t *row, const gui_file_manager_entry *entry, bool selected
)
{
	char details[64];
	char accessible[GUI_FILE_MANAGER_NAME_MAX + sizeof(details) + 2U];
	lv_obj_t *icon;

	if (!row || !entry) {
		errno = EINVAL;
		return -1;
	}
	gui_file_manager_entry_details(entry, details, sizeof(details));
	aux_m3_list_item_set_headline(row, entry->name);
	aux_m3_list_item_set_supporting(row, details);
	aux_m3_list_item_set_selected(row, selected);
	snprintf(accessible, sizeof(accessible), "%s %s", entry->name, details);
	if (aux_lv_set_accessible_name(row, accessible) < 0)
		return -1;
	icon = lv_obj_get_child(row, 0);
	if (icon)
		lv_label_set_text(icon, gui_file_manager_entry_icon(entry));
	return 0;
}

int gui_file_manager_surface_select(
	bool *selected, size_t count, size_t *selected_count,
	size_t *anchor, size_t *cursor, size_t index,
	gui_file_manager_selection_mode mode
)
{
	size_t first, last;

	if (!selected || !selected_count || !anchor || !cursor ||
	    index >= count || mode > GUI_FILE_MANAGER_SELECT_RANGE) {
		errno = EINVAL;
		return -1;
	}
	if (mode == GUI_FILE_MANAGER_SELECT_REPLACE) {
		memset(selected, 0, count * sizeof(*selected));
		selected[index] = true;
		*selected_count = 1;
		*anchor = *cursor = index;
	} else if (mode == GUI_FILE_MANAGER_SELECT_TOGGLE) {
		selected[index] = !selected[index];
		if (selected[index])
			(*selected_count)++;
		else if (*selected_count)
			(*selected_count)--;
		*anchor = *cursor = index;
	} else {
		if (*anchor == SIZE_MAX || *anchor >= count)
			return gui_file_manager_surface_select(
				selected, count, selected_count, anchor, cursor, index,
				GUI_FILE_MANAGER_SELECT_REPLACE
			);
		first = *anchor < index ? *anchor : index;
		last = *anchor > index ? *anchor : index;
		for (size_t at = 0; at < count; at++)
			selected[at] = at >= first && at <= last;
		*selected_count = last - first + 1U;
		*cursor = index;
	}
	return 1;
}

int gui_file_manager_surface_select_all(
	bool *selected, size_t count, size_t *selected_count,
	size_t *anchor, size_t *cursor
)
{
	if (!selected || !selected_count || !anchor || !cursor) {
		errno = EINVAL;
		return -1;
	}
	if (!count || *selected_count == count)
		return 0;
	for (size_t index = 0; index < count; index++)
		selected[index] = true;
	*selected_count = count;
	if (*cursor >= count)
		*cursor = 0;
	*anchor = *cursor;
	return 1;
}
