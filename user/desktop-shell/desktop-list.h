/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_LIST_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_LIST_H

#include<stddef.h>
#include<stdint.h>

typedef struct desktop_shell_desktop_list desktop_shell_desktop_list;

struct desktop_shell_desktop_list{
	uint32_t*items;
	size_t count;
	size_t capacity;
};

extern int desktop_shell_desktop_list_append(desktop_shell_desktop_list*list,uint32_t id);
extern size_t desktop_shell_desktop_list_find(const desktop_shell_desktop_list*list,uint32_t id);
extern void desktop_shell_desktop_list_sort(desktop_shell_desktop_list*list);
extern void desktop_shell_desktop_list_clear(desktop_shell_desktop_list*list);

#endif
