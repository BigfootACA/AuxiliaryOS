/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_DESKTOP_ENTRY_H
#define AUXILIARYOS_GUI_DESKTOP_ENTRY_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define GUI_DESKTOP_ENTRY_FILE_MAX (64U*1024U)
#define GUI_DESKTOP_ENTRY_ID_MAX 96U
#define GUI_DESKTOP_ENTRY_NAME_MAX 128U
#define GUI_DESKTOP_ENTRY_LOCALE_MAX 32U
#define GUI_DESKTOP_ENTRY_PATH_MAX 512U
#define GUI_DESKTOP_ENTRY_MIME_MAX 64U
#define GUI_DESKTOP_ENTRY_NAMES_MAX 16U
#define GUI_DESKTOP_ENTRY_GROUPS_MAX 32U

typedef struct gui_desktop_entry_name{
	char locale[GUI_DESKTOP_ENTRY_LOCALE_MAX];
	char name[GUI_DESKTOP_ENTRY_NAME_MAX];
}gui_desktop_entry_name;

typedef struct gui_desktop_entry{
	char id[GUI_DESKTOP_ENTRY_ID_MAX];
	char name[GUI_DESKTOP_ENTRY_NAME_MAX];
	char exec[GUI_DESKTOP_ENTRY_PATH_MAX];
	char program[GUI_DESKTOP_ENTRY_PATH_MAX];
	char icon[GUI_DESKTOP_ENTRY_ID_MAX];
	char mime_types[GUI_DESKTOP_ENTRY_MIME_MAX][64];
	gui_desktop_entry_name localized[GUI_DESKTOP_ENTRY_NAMES_MAX];
	size_t mime_type_count;
	size_t localized_count;
	/* Capability bits the app asks for; the shell trusts system entries only. */
	uint64_t capabilities;
	uint32_t groups;
	/* X-AuxiliaryOS-Identity=session: a system package runs as the session's apps do. */
	bool session_identity;
}gui_desktop_entry;

/* Parses one [Desktop Entry] application file; no Name is valid for a label fallback. */
extern int gui_desktop_entry_parse(
	gui_desktop_entry*entry,const char*data,size_t length,const char*id
);
extern int gui_desktop_entry_load(gui_desktop_entry*entry,const char*path);
extern int gui_desktop_entry_id_from_path(
	char*id,size_t size,const char*path
);
/* Resolves Name[locale], then Name; NULL when neither supplies a name. */
extern const char*gui_desktop_entry_resolve_name(
	const gui_desktop_entry*entry,const char*locale
);
extern size_t gui_desktop_entry_group_ids(uint32_t groups,uint32_t*ids,size_t capacity);
extern const char*gui_desktop_entry_name_list(
	const char*default_name,const gui_desktop_entry_name*names,size_t count,
	const char*locale
);

#endif
