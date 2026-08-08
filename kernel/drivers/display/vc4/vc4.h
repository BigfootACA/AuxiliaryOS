/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _DRIVERS_DISPLAY_VC4_H
#define _DRIVERS_DISPLAY_VC4_H

#include<kernel/drm.h>

#define VC4_HVS_CHANNELS 3U
#define VC4_PIXELVALVES 5U

typedef struct vc4_drm vc4_drm;
typedef struct vc4_hvs vc4_hvs;
typedef struct vc4_pixelvalve vc4_pixelvalve;

struct vc4_drm{
	drm_device drm;
	device*dev;
	vc4_hvs*hvs;
	vc4_pixelvalve*pixelvalves[VC4_PIXELVALVES];
};

extern vc4_drm*vc4_drm_get(void);
extern vc4_hvs*vc4_hvs_get(void);
extern drm_plane*vc4_hvs_plane(vc4_hvs*hvs,unsigned channel);
extern int vc4_hvs_bind_crtc(vc4_hvs*hvs,drm_crtc*crtc,unsigned channel);
extern int vc4_hvs_channel_enable(vc4_hvs*hvs,unsigned channel,
	const drm_mode*mode);
extern void vc4_hvs_channel_disable(vc4_hvs*hvs,unsigned channel);
extern int vc4_hvs_channel_flush(vc4_hvs*hvs,unsigned channel);
extern vc4_pixelvalve*vc4_pixelvalve_get(unsigned index);
extern drm_crtc*vc4_pixelvalve_crtc(vc4_pixelvalve*pv);

#endif
