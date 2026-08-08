/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner sun4i DRM master, adapted from Linux sun4i_drv.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include"sun4i.h"

static sun4i_drm*sun4i_active;

sun4i_drm*sun4i_drm_get(void){
	return sun4i_active&&sun4i_active->drm.registered?sun4i_active:NULL;
}

static int sun4i_drm_probe(device*dev){
	sun4i_drm*priv;
	if(unlikely(!dev||!(priv=dev->data)))RET(EINVAL);
	if(sun4i_active&&sun4i_active!=priv)RET(EBUSY);
	CHKRET(drm_device_register(&priv->drm,dev,"sun4i-drm"));
	priv->dev=dev,sun4i_active=priv;
	dev_info(dev,"Allwinner display engine DRM master");
	return 0;
}

static const of_match sun4i_drm_of_match[]={
	{"allwinner,sun8i-h3-display-engine",NULL},
	{NULL,NULL},
};

static driver sun4i_drm_driver={
	.id="sun4i-drm",.name="Allwinner sun4i DRM master",
	.type=DRIVER_GENERIC,.data_size=sizeof(sun4i_drm),
	.probe=sun4i_drm_probe,.of=(of_match*)sun4i_drm_of_match,
};

REGISTER_DRIVER(sun4i_drm_driver);
