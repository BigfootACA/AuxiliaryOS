/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_APP_REGISTRY_H
#define AUXILIARYOS_GUI_APP_REGISTRY_H

#include<gui/desktop-entry.h>
#include<gui/mime.h>
#include<signal.h>
#include<stddef.h>
#include<sys/types.h>

#define GUI_APP_REGISTRY_PATH "/system/applications"
#define GUI_APP_REGISTRY_DIRECTORY "/usr/share/auxiliaryos/apps"
#define GUI_APP_REGISTRY_LIMIT 256U
#define GUI_APP_REGISTRY_ID_MAX 96U

typedef struct gui_app_registry_entry gui_app_registry_entry;
typedef struct gui_app_registry gui_app_registry;

struct gui_app_registry_entry{
	char*id;
	char*name;
	char*program;
	char*icon;
	/* The activity pkgd launches for a package; NULL for a program of the image. */
	char*activity;
	gui_desktop_entry_name*localized_names;
	size_t localized_name_count;
	char**media_types;
	size_t media_type_count;
	size_t media_type_capacity;
};

struct gui_app_registry{
	gui_app_registry_entry*items;
	size_t count;
	size_t capacity;
};

extern bool gui_app_registry_id_valid(const char*id);
extern const char*gui_app_registry_entry_title(
	const gui_app_registry_entry*entry,const char*locale
);
extern void gui_app_registry_entry_clear(gui_app_registry_entry*entry);
extern int gui_app_registry_entry_copy(
	gui_app_registry_entry*copy,const gui_app_registry_entry*entry
);
extern int gui_app_registry_entry_load(
	gui_app_registry_entry*entry,const char*path
);
extern int gui_app_registry_add(
	gui_app_registry*registry,const gui_app_registry_entry*entry
);
extern int gui_app_registry_remove(gui_app_registry*registry,const char*id);
extern const gui_app_registry_entry*gui_app_registry_find(
	const gui_app_registry*registry,const char*id
);
extern bool gui_app_registry_handles(
	const gui_app_registry_entry*entry,const char*media_type
);
extern int gui_app_registry_load_dir(gui_app_registry*registry,const char*path);
extern void gui_app_registry_clear(gui_app_registry*registry);
extern int gui_app_registry_query(gui_app_registry*registry);
/* Adds the packages the caller may launch, none in place of an application already there. */
extern int gui_app_registry_add_packages(gui_app_registry*registry);
extern int gui_app_registry_register(const gui_app_registry_entry*entry);
extern int gui_app_registry_unregister(const char*id);
extern int gui_app_registry_get_default(
	const gui_app_registry*registry,const char*media_type,char*id,size_t capacity
);
extern int gui_app_registry_set_default(
	const gui_app_registry*registry,const char*media_type,const char*id
);
extern int gui_app_registry_delete_default(const char*media_type);
extern int gui_app_registry_serve(
	gui_app_registry*registry,volatile sig_atomic_t*stop
);

#endif
