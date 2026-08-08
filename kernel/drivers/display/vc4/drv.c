/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom VC4/VC5 DRM master, adapted from Linux vc4_drv.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include"vc4.h"

static vc4_drm*active_vc4;

vc4_drm*vc4_drm_get(void){
	return active_vc4&&active_vc4->drm.registered?active_vc4:NULL;
}

static int vc4_drm_probe(device*dev){
	vc4_drm*vc4;
	if(unlikely(!dev||!(vc4=dev->data)))RET(EINVAL);
	if(active_vc4&&active_vc4!=vc4)RET(EBUSY);
	CHKRET(drm_device_register(&vc4->drm,dev,"vc4"));
	vc4->dev=dev,active_vc4=vc4;
	dev_info(dev,"Broadcom VC5 DRM master");
	return 0;
}

static const of_match vc4_drm_of_match[]={
	{"brcm,bcm2711-vc5",NULL},
	{"brcm,bcm2835-vc4",NULL},
	{NULL,NULL},
};

static driver vc4_drm_driver={
	.id="vc4-drm",.name="Broadcom VC4/VC5 DRM master",
	.type=DRIVER_GENERIC,.data_size=sizeof(vc4_drm),
	.probe=vc4_drm_probe,.of=(of_match*)vc4_drm_of_match,
};

REGISTER_DRIVER(vc4_drm_driver);
