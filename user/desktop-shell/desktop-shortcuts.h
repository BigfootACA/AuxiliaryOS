/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_SHORTCUTS_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_DESKTOP_SHORTCUTS_H

#include"launcher-page.h"
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define DESKTOP_SHELL_SHORTCUT_NO_INDEX ((size_t)-1)

typedef struct desktop_shell_shortcut_rect desktop_shell_shortcut_rect;
typedef struct desktop_shell_shortcut_layout desktop_shell_shortcut_layout;
typedef struct desktop_shell_shortcut_hit desktop_shell_shortcut_hit;

typedef enum desktop_shell_shortcut_hit_kind{
	DESKTOP_SHELL_SHORTCUT_HIT_NONE,
	DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION,
	DESKTOP_SHELL_SHORTCUT_HIT_PREVIOUS,
	DESKTOP_SHELL_SHORTCUT_HIT_NEXT,
}desktop_shell_shortcut_hit_kind;

struct desktop_shell_shortcut_rect{
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

struct desktop_shell_shortcut_layout{
	desktop_shell_launcher_page page;
	desktop_shell_shortcut_rect workspace;
	desktop_shell_shortcut_rect previous;
	desktop_shell_shortcut_rect indicator;
	desktop_shell_shortcut_rect next;
	int32_t grid_x;
	int32_t grid_y;
	uint32_t columns;
	uint32_t rows;
	uint32_t tile_width;
	uint32_t tile_height;
	uint32_t horizontal_gap;
	uint32_t vertical_gap;
	bool compact;
};

struct desktop_shell_shortcut_hit{
	desktop_shell_shortcut_hit_kind kind;
	size_t index;
};

extern desktop_shell_shortcut_layout desktop_shell_shortcut_layout_make(
	int32_t x,int32_t y,uint32_t width,uint32_t height,
	size_t count,size_t requested_page
);
extern desktop_shell_shortcut_rect desktop_shell_shortcut_layout_rect(
	const desktop_shell_shortcut_layout*layout,size_t index
);
extern desktop_shell_shortcut_hit desktop_shell_shortcut_layout_hit(
	const desktop_shell_shortcut_layout*layout,int32_t x,int32_t y
);
extern uint32_t desktop_shell_shortcut_workarea_bottom(
	const desktop_shell_shortcut_layout*layout,uint32_t output_height
);

#endif
