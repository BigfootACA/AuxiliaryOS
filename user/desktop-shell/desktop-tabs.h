/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_TABS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_TABS_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef enum desktop_shell_tab_hit_kind desktop_shell_tab_hit_kind;
typedef struct desktop_shell_tab_layout desktop_shell_tab_layout;
typedef struct desktop_shell_tab_hit desktop_shell_tab_hit;

enum desktop_shell_tab_hit_kind{
	DESKTOP_SHELL_TAB_HIT_NONE,
	DESKTOP_SHELL_TAB_HIT_DESKTOP,
	DESKTOP_SHELL_TAB_HIT_PREVIOUS,
	DESKTOP_SHELL_TAB_HIT_NEXT,
};

struct desktop_shell_tab_layout{
	int32_t x;
	int32_t previous_x;
	int32_t next_x;
	int32_t end_x;
	uint32_t stride;
	uint32_t item_width;
	uint32_t page_width;
	uint32_t right_reserve;
	size_t capacity;
	size_t first;
	size_t shown;
	size_t page;
	size_t page_count;
	bool paged;
};

struct desktop_shell_tab_hit{
	desktop_shell_tab_hit_kind kind;
	size_t index;
};

extern desktop_shell_tab_layout desktop_shell_tab_layout_make(
	uint32_t width,size_t count,size_t requested_page
);
extern desktop_shell_tab_hit desktop_shell_tab_layout_hit(
	const desktop_shell_tab_layout*layout,int32_t x,int32_t y
);

#endif
