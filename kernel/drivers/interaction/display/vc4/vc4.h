/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_VC4_VC4_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_VC4_VC4_H

#include<kernel/interaction/display/display.h>

#define VC4_HVS_CHANNELS 3U
#define VC4_PIXELVALVES 5U

typedef struct vc4_display vc4_display;
typedef struct vc4_hvs vc4_hvs;
typedef struct vc4_pixelvalve vc4_pixelvalve;

typedef enum vc4_generation{
	VC4_GENERATION_4=4,
	VC4_GENERATION_5=5,
	VC4_GENERATION_6=6,
}vc4_generation;

struct vc4_display{
	display_pipeline pipeline;
	device*dev;
	vc4_hvs*hvs;
	vc4_pixelvalve*pixelvalves[VC4_PIXELVALVES];
	vc4_generation generation;
};

extern vc4_display*vc4_display_get(void);
extern vc4_hvs*vc4_hvs_get(void);
extern display_plane*vc4_hvs_plane(vc4_hvs*hvs,unsigned channel);
extern int vc4_hvs_bind_crtc(vc4_hvs*hvs,display_crtc*crtc,unsigned channel);
extern int vc4_hvs_channel_enable(vc4_hvs*hvs,unsigned channel,const display_timing*mode);
extern void vc4_hvs_channel_disable(vc4_hvs*hvs,unsigned channel);
extern int vc4_hvs_channel_flush(vc4_hvs*hvs,unsigned channel);
extern vc4_pixelvalve*vc4_pixelvalve_get(unsigned index);
extern display_crtc*vc4_pixelvalve_crtc(vc4_pixelvalve*pv);

#endif
