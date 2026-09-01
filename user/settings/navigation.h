/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_NAVIGATION_H
#define AUXILIARYOS_USER_SETTINGS_NAVIGATION_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define SETTINGS_MENU_NO_SELECTION ((size_t)-1)

extern size_t settings_menu_move(
	const bool*selectable,size_t count,size_t current,bool forward
);
extern size_t settings_menu_edge(
	const bool*selectable,size_t count,bool last
);

#endif
