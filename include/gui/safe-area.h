/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SAFE_AREA_H
#define AUXILIARYOS_GUI_SAFE_AREA_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/geometry.h>

#define GUI_SAFE_AREA_MAX_CUTOUTS 4U
#define GUI_SAFE_AREA_CORNER_COUNT 4U

typedef enum gui_clip_kind{
	GUI_CLIP_UNKNOWN=0,
	GUI_CLIP_RECT=1,
	GUI_CLIP_CIRCLE=2,
}gui_clip_kind;

typedef struct gui_clip{
	gui_clip_kind kind;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t cx;
	uint32_t cy;
	uint32_t radius;
}gui_clip;

typedef struct gui_cutout{
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
}gui_cutout;

/* Geometry in the panel's native pixel coordinates, before the shell rotates it. */
typedef struct gui_safe_area{
	gui_clip clip;
	uint32_t cutout_count;
	gui_cutout cutouts[GUI_SAFE_AREA_MAX_CUTOUTS];
	/* Top-left, top-right, bottom-right and bottom-left radii. */
	uint32_t corner_radius[GUI_SAFE_AREA_CORNER_COUNT];
}gui_safe_area;

typedef struct gui_safe_insets{
	uint32_t left;
	uint32_t top;
	uint32_t right;
	uint32_t bottom;
}gui_safe_insets;

extern void gui_safe_area_clear(gui_safe_area*area);
extern bool gui_safe_area_empty(const gui_safe_area*area);
extern int gui_safe_area_add_cutout(
	gui_safe_area*area,uint32_t x,uint32_t y,uint32_t width,uint32_t height
);
/* Convert the panel geometry to the insets of a surface with the given logical size. */
extern int gui_safe_area_insets(
	const gui_safe_area*area,uint32_t rotation,uint32_t width,uint32_t height,
	gui_safe_insets*insets
);
/* The rectangle content keeps inside: the surface minus the four insets. */
extern int gui_safe_area_content_rect(
	const gui_safe_area*area,uint32_t rotation,uint32_t width,uint32_t height,
	gui_rect*rect
);

#endif
