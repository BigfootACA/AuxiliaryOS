/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _GUI_IMAGE_RASTER_H
#define _GUI_IMAGE_RASTER_H

#include<gui/image.h>

extern int gui_image_decode_raster_animation(
	const void*data,size_t length,uint32_t size,bool animate,gui_image_animation*image
);

#endif
