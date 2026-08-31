/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_OUTPUT_LIST_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_OUTPUT_LIST_H

#include<stdbool.h>
#include<stdint.h>

typedef struct desktop_shell_output_list{
	unsigned*items;
	size_t count;
	size_t capacity;
}desktop_shell_output_list;

extern bool desktop_shell_output_list_contains(
	const desktop_shell_output_list*list,unsigned output
);
extern bool desktop_shell_output_parse_name(const char*name,unsigned*output);
extern int desktop_shell_output_list_add(
	desktop_shell_output_list*list,unsigned output
);
extern void desktop_shell_output_list_sort(desktop_shell_output_list*list);
extern void desktop_shell_output_list_destroy(desktop_shell_output_list*list);

#endif
