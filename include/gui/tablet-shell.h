/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TABLET_SHELL_H
#define AUXILIARYOS_GUI_TABLET_SHELL_H

#include<gui/geometry.h>
#include<stdint.h>

#define GUI_TABLET_SPLIT_RATIO_SCALE 10000U

typedef struct gui_tablet_split_layout{
	gui_rect left;
	gui_rect right;
	gui_rect divider;
}gui_tablet_split_layout;

extern int gui_tablet_split_layout_make(
	const gui_rect*workspace,uint32_t divider_width,uint32_t ratio,
	uint32_t minimum_left_width,uint32_t minimum_right_width,
	gui_tablet_split_layout*layout
);
extern int gui_tablet_split_ratio_at(
	const gui_rect*workspace,uint32_t divider_width,int64_t x,
	uint32_t minimum_left_width,uint32_t minimum_right_width,
	uint32_t*ratio
);

#endif
