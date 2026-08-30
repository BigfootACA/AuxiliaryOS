/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_INPUT_OPTIONS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_INPUT_OPTIONS_H

#include<stdbool.h>
#include<stdint.h>

typedef struct desktop_shell_input_spec desktop_shell_input_spec;
typedef struct desktop_shell_input_specs desktop_shell_input_specs;

struct desktop_shell_input_spec{
	const char*path;
	unsigned output;
	bool output_bound;
};

struct desktop_shell_input_specs{
	desktop_shell_input_spec*items;
	size_t count;
	size_t capacity;
};

extern int desktop_shell_input_specs_add(
	desktop_shell_input_specs*specs,const char*path,
	unsigned output,bool output_bound
);
extern void desktop_shell_input_specs_clear(desktop_shell_input_specs*specs);

#endif
