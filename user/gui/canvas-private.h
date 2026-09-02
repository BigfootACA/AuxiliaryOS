/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_CANVAS_PRIVATE_H
#define AUXILIARYOS_GUI_CANVAS_PRIVATE_H

#include<gui/canvas.h>

extern int gui_canvas_blend_mask(
	gui_canvas*canvas,gui_point position,const uint8_t*mask,size_t mask_size,
	size_t stride,uint32_t width,uint32_t height,gui_color color
);

#endif
