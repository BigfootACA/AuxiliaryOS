/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_MENU_H
#define AUXILIARYOS_USER_SETTINGS_MENU_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define SETTINGS_MENU_NO_SELECTION ((size_t)-1)

typedef void(*settings_menu_action)(void*user);
typedef struct settings_menu_row settings_menu_row;
typedef struct settings_menu settings_menu;

struct settings_menu_row{
	char*text;
	settings_menu_action action;
	void*user;
};

struct settings_menu{
	settings_menu_row*rows;
	size_t count;
	size_t capacity;
	size_t focused;
	size_t first_visible;
	settings_menu_action retained_action;
	void*retained_user;
};

extern void settings_row_menu_init(settings_menu*menu);
extern void settings_row_menu_reset(settings_menu*menu);
extern void settings_row_menu_destroy(settings_menu*menu);
extern int settings_row_menu_add(
	settings_menu*menu,const char*text,settings_menu_action action,void*user
);
extern bool settings_row_menu_focus(settings_menu*menu,size_t index);
extern bool settings_row_menu_normalize(settings_menu*menu);
extern bool settings_row_menu_move(settings_menu*menu,bool forward);
extern bool settings_row_menu_edge(settings_menu*menu,bool last);
extern bool settings_row_menu_scroll(settings_menu*menu,int rows,size_t visible_count);
extern bool settings_row_menu_ensure_visible(settings_menu*menu,size_t visible_count);

#endif
