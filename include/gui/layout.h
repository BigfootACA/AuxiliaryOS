/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LAYOUT_H
#define AUXILIARYOS_GUI_LAYOUT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/geometry.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum gui_layout_direction gui_layout_direction;
typedef enum gui_layout_justify gui_layout_justify;
typedef enum gui_layout_align gui_layout_align;
typedef struct gui_layout_item gui_layout_item;

enum gui_layout_direction{
	GUI_LAYOUT_ROW,
	GUI_LAYOUT_COLUMN,
};

enum gui_layout_justify{
	GUI_LAYOUT_START,
	GUI_LAYOUT_CENTER,
	GUI_LAYOUT_END,
	GUI_LAYOUT_SPACE_BETWEEN,
	GUI_LAYOUT_SPACE_AROUND,
};

enum gui_layout_align{
	GUI_LAYOUT_ALIGN_START,
	GUI_LAYOUT_ALIGN_CENTER,
	GUI_LAYOUT_ALIGN_END,
	GUI_LAYOUT_ALIGN_STRETCH,
};

struct gui_layout_item{
	gui_size minimum;
	gui_size preferred;
	gui_size maximum;
	uint16_t flex;
	bool visible;
	gui_rect frame;
};

extern int gui_layout_flex(
	const gui_rect*container,gui_layout_item*items,size_t count,
	gui_layout_direction direction,uint32_t gap,
	gui_layout_justify justify,gui_layout_align align
);

#ifdef __cplusplus
}
#endif

#endif
