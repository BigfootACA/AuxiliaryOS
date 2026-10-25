/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _GUI_IMAGE_PIXELS_H
#define _GUI_IMAGE_PIXELS_H
#include<stdint.h>
#include<stddef.h>

extern void gui_image_rgba_to_bgra_c(uint32_t*dest,const uint8_t*source,size_t count);
extern void gui_image_rgba_to_bgra(uint32_t*dest,const uint8_t*source,size_t count);
extern void gui_image_rgba_to_bgra_neon(uint32_t*dest,const uint8_t*source,size_t count);
#if defined(__aarch64__)
extern void gui_image_rgba_to_bgra_sve2(uint32_t*dest,const uint8_t*source,size_t count);
#endif
#endif
