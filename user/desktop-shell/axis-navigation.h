/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_AXIS_NAVIGATION_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_AXIS_NAVIGATION_H

#include<stddef.h>
#include<stdint.h>

extern int desktop_shell_axis_steps(
	int64_t*vertical_remainder,int64_t*horizontal_remainder,
	uint16_t code,int64_t value
);
extern size_t desktop_shell_axis_page(size_t current,size_t count,int steps);
extern size_t desktop_shell_axis_wrap(size_t current,size_t count,int steps);

#endif
