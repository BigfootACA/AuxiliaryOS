/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_SUN4I_SUN4I_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_SUN4I_SUN4I_H

#include<stdbool.h>
#include<kernel/interaction/display/display.h>

typedef struct sun4i_display sun4i_display;
typedef struct sun8i_mixer sun8i_mixer;
typedef struct sun4i_tcon sun4i_tcon;

struct sun4i_display{
	display_pipeline pipeline;
	device*dev;
	sun8i_mixer*mixer;
	sun4i_tcon*tcon;
};

extern sun4i_display*sun4i_display_get(void);
extern sun8i_mixer*sun8i_mixer_get(void);
extern sun4i_tcon*sun4i_tcon_get(void);
extern display_plane*sun8i_mixer_plane(sun8i_mixer*mixer);
extern int sun8i_mixer_bind_crtc(sun8i_mixer*mixer,display_crtc*crtc);
extern int sun8i_mixer_flush(sun8i_mixer*mixer,const display_timing*mode);
extern display_crtc*sun4i_tcon_crtc(sun4i_tcon*tcon);
extern int sun8i_tcon_top_configure(unsigned mixer,unsigned tcon,bool hdmi);

#endif
