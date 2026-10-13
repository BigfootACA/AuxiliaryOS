/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom VC4/VC5 display pipeline master, adapted from Linux vc4_drv.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"vc4.h"

static vc4_display*active_vc4;

vc4_display*vc4_display_get(void){
	return active_vc4&&active_vc4->pipeline.initialized?active_vc4:NULL;
}

static int vc4_display_probe(device*dev){
	vc4_display*vc4;
	vc4_generation generation;
	if(unlikely(!dev||!(vc4=dev->data)||!dev->of.match))RET(EINVAL);
	generation=(vc4_generation)(uintptr_t)dev->of.match->data;
	if(unlikely(!generation))RET(EINVAL);
	if(active_vc4&&active_vc4!=vc4)RET(EBUSY);
	CHKRET(display_pipeline_init(&vc4->pipeline,dev,"vc4"));
	vc4->dev=dev;
	vc4->generation=generation;
	active_vc4=vc4;
	dev_info(dev,"Broadcom VC%u display pipeline master",(unsigned)generation);
	return 0;
}

static const of_match vc4_display_of_match[]={
	{"brcm,bcm2711-vc5",(void*)(uintptr_t)VC4_GENERATION_5},
	{"brcm,bcm2712-vc6",(void*)(uintptr_t)VC4_GENERATION_6},
	{"brcm,bcm2835-vc4",(void*)(uintptr_t)VC4_GENERATION_4},
	{"brcm,cygnus-vc4",(void*)(uintptr_t)VC4_GENERATION_4},
	{NULL,NULL},
};

static driver vc4_display_driver={
	.id="vc4-pipeline",
	.name="Broadcom VC4/VC5 display pipeline master",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(vc4_display),
	.probe=vc4_display_probe,
	.of=(of_match*)vc4_display_of_match,
};

REGISTER_DRIVER(vc4_display_driver);
