/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H

#include<gui/app-registry.h>
#include<gui/desktop-entry.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>

/* Where each application describes itself, one desktop entry apiece. */
#define DESKTOP_SHELL_APPLICATIONS_DIR "/usr/share/auxiliaryos/apps"

typedef struct desktop_shell_launcher_app desktop_shell_launcher_app;
typedef struct desktop_shell_launcher_apps desktop_shell_launcher_apps;

struct desktop_shell_launcher_app{
	char*id;
	/* The default Name in the supplied desktop entry. */
	char*name;
	char*program;
	/* The package manifest's label, used only when the entry has no Name. */
	char*label;
	/* The icon theme's name for it; NULL takes the program's. */
	char*icon;
	char*program_args;
	gui_desktop_entry_name*localized_names;
	size_t localized_name_count;
	char**mime_types;
	size_t mime_type_count;
	/* Capabilities granted at launch: declared by a system entry, else none. */
	uint64_t capabilities;
	uint32_t groups;
	/* Shipped in the system image; nothing else may replace its entry. */
	bool system;
};

struct desktop_shell_launcher_apps{
	desktop_shell_launcher_app*items;
	size_t*filtered;
	size_t count;
	size_t capacity;
	size_t filtered_count;
};

extern int desktop_shell_launcher_apps_add(
	desktop_shell_launcher_apps*apps,const char*name,const char*program
);
/* Adds a copy of entry, or updates the application of the same program. */
extern int desktop_shell_launcher_apps_add_entry(
	desktop_shell_launcher_apps*apps,const desktop_shell_launcher_app*entry
);
extern int desktop_shell_launcher_apps_add_spec(
	desktop_shell_launcher_apps*apps,const char*spec
);
/* Adds the application a supplied desktop entry describes. */
extern int desktop_shell_launcher_apps_load(desktop_shell_launcher_apps*apps,const char*path);
/* Unknown files are ignored; malformed desktop entries fail. */
extern int desktop_shell_launcher_apps_load_dir(desktop_shell_launcher_apps*apps,const char*dir);
/* Adds one package-registry record, parsing its installed desktop descriptor. */
extern int desktop_shell_launcher_apps_add_registry(
	desktop_shell_launcher_apps*apps,const char*id,const char*name,
	const char*exec,const char*icon,const char*descriptor
);
/* Adds the applications pkgd has committed to its /system/apps registry. */
extern int desktop_shell_launcher_apps_load_registry(desktop_shell_launcher_apps*apps);
/* The supplied Name[locale], default Name, or the manifest label. */
extern const char*desktop_shell_launcher_app_title(const desktop_shell_launcher_app*app);
extern void desktop_shell_launcher_apps_filter(
	desktop_shell_launcher_apps*apps,const char*query
);
extern void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps);
/* Whether program is path or its copy under /kifs, as entries name /kifs/bin/X. */
extern bool desktop_shell_program_is(const char*program,const char*path);

#endif
