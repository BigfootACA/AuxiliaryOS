/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_HISTORY_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_HISTORY_H

#include<stddef.h>
#include<stdint.h>

typedef struct desktop_shell_mobile_history desktop_shell_mobile_history;

struct desktop_shell_mobile_history{
	uint32_t*items;
	size_t count;
	size_t capacity;
};

extern int desktop_shell_mobile_history_push(
	desktop_shell_mobile_history*history,uint32_t view
);
extern int desktop_shell_mobile_history_pop(
	desktop_shell_mobile_history*history,uint32_t*view
);
extern void desktop_shell_mobile_history_clear(
	desktop_shell_mobile_history*history
);
extern void desktop_shell_mobile_history_destroy(
	desktop_shell_mobile_history*history
);

#endif
