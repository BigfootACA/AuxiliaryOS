/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H

#include<gui/app-registry.h>
#include<stddef.h>
#include<stdint.h>

/* Where each application describes itself, one XML file apiece. */
#define DESKTOP_SHELL_APPLICATIONS_DIR "/usr/share/auxiliaryos/apps"

typedef struct desktop_shell_launcher_app desktop_shell_launcher_app;
typedef struct desktop_shell_launcher_apps desktop_shell_launcher_apps;

struct desktop_shell_launcher_app{
	char*id;
	/* The name as the application's entry writes it: in its domain, the msgid of the name it shows. */
	char*name;
	char*program;
	/* The application's gettext domain; NULL shows the name as it is. */
	char*domain;
	/* The icon theme's name for it; NULL takes the program's. */
	char*icon;
	char*program_args;
	char**mime_types;
	size_t mime_type_count;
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
/*
 * Adds the application an XML entry describes:
 *   <application id="terminal" domain="terminal">
 *     <name>Terminal</name><exec>/bin/terminal</exec><icon>terminal</icon>
 *   </application>
 */
extern int desktop_shell_launcher_apps_load(desktop_shell_launcher_apps*apps,const char*path);
/* Every *.xml in dir, by file name; an entry that cannot be read is reported and skipped. */
extern int desktop_shell_launcher_apps_load_dir(desktop_shell_launcher_apps*apps,const char*dir);
/* Adds the applications pkgd has committed to its /system/apps registry. */
extern int desktop_shell_launcher_apps_load_registry(desktop_shell_launcher_apps*apps);
/* The name to show, in the application's own translation for the current locale. */
extern const char*desktop_shell_launcher_app_title(const desktop_shell_launcher_app*app);
extern void desktop_shell_launcher_apps_filter(
	desktop_shell_launcher_apps*apps,const char*query
);
extern void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps);

#endif
