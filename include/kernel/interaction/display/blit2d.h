/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_BLIT2D_H
#define _KERNEL_INTERACTION_DISPLAY_BLIT2D_H

#include<kernel/interaction/display/gfx2d.h>

#define BLIT2D_ENGINE_RGA "rga"
#define BLIT2D_ENGINE_QCOM_ROT "qcom-rot"

#if defined(HAVE_display_layer_view)&&defined(HAVE_area)&&defined(HAVE_screen)
typedef gfx2d_engine blit2d_engine;
typedef gfx2d_ops blit2d_ops;
#define blit2d_engine_register gfx2d_engine_register
#define blit2d_engine_unregister gfx2d_engine_unregister
extern blit2d_engine*blit2d_engine_get(const char*name);
extern blit2d_engine*blit2d_default_engine(void);
extern bool blit2d_engine_available(void);
extern int blit2d_compose(
	screen*output,const display_layer_view*layers,
	size_t layer_count,const area*dirty
);
extern int blit2d_fill(screen*output,const area*dirty,color fill);
extern int blit2d_copy(
	screen*output,const area*dest,const void*src,size_t src_stride,
	color_format src_format,const area*src_rect
);
#endif

#endif
