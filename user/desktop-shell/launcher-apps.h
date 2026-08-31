/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_APPS_H

#include<stdint.h>

typedef struct desktop_shell_launcher_app desktop_shell_launcher_app;
typedef struct desktop_shell_launcher_apps desktop_shell_launcher_apps;

struct desktop_shell_launcher_app{
	char*name;
	char*program;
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
extern int desktop_shell_launcher_apps_add_spec(
	desktop_shell_launcher_apps*apps,const char*spec
);
extern void desktop_shell_launcher_apps_filter(
	desktop_shell_launcher_apps*apps,const char*query
);
extern void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps);

#endif
