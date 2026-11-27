/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_CAR_DISPATCH_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_CAR_DISPATCH_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef enum desktop_shell_car_input_kind{
	DESKTOP_SHELL_CAR_INPUT_KEY,
	DESKTOP_SHELL_CAR_INPUT_AXIS,
	DESKTOP_SHELL_CAR_INPUT_SEARCH,
}desktop_shell_car_input_kind;

typedef enum desktop_shell_launcher_surface{
	DESKTOP_SHELL_LAUNCHER_DESKTOP,
	DESKTOP_SHELL_LAUNCHER_MOBILE,
	DESKTOP_SHELL_LAUNCHER_CAR,
}desktop_shell_launcher_surface;

extern bool desktop_shell_car_input_allowed(
	bool car_mode,bool mobile_home,desktop_shell_car_input_kind kind,
	bool ctrl,bool alt,bool meta
);

extern bool desktop_shell_car_page_transition(
	bool car_mode,bool mobile_home,size_t current_page,size_t requested_page,
	size_t page_count,size_t capacity,size_t count,size_t*selection
);

extern bool desktop_shell_car_home_state_normalize(
	bool search_visible,size_t page_first,size_t page_shown,size_t count,
	char*search_query,size_t*search_length,size_t*selection
);

extern bool desktop_shell_launcher_state_transition(
	desktop_shell_launcher_surface from,desktop_shell_launcher_surface to,
	size_t page_first,size_t page_shown,size_t count,
	char*search_query,size_t*search_length,size_t*selection
);

#endif
