/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _DRIVERS_DISPLAY_SUN4I_H
#define _DRIVERS_DISPLAY_SUN4I_H

#include<kernel/drm.h>

typedef struct sun4i_drm sun4i_drm;
typedef struct sun8i_mixer sun8i_mixer;
typedef struct sun4i_tcon sun4i_tcon;

struct sun4i_drm{
	drm_device drm;
	device*dev;
	sun8i_mixer*mixer;
	sun4i_tcon*tcon;
};

extern sun4i_drm*sun4i_drm_get(void);
extern sun8i_mixer*sun8i_mixer_get(void);
extern sun4i_tcon*sun4i_tcon_get(void);
extern drm_plane*sun8i_mixer_plane(sun8i_mixer*mixer);
extern int sun8i_mixer_bind_crtc(sun8i_mixer*mixer,drm_crtc*crtc);
extern int sun8i_mixer_flush(sun8i_mixer*mixer,const drm_mode*mode);
extern drm_crtc*sun4i_tcon_crtc(sun4i_tcon*tcon);

#endif
