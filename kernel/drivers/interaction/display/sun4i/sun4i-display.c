/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner sun4i display pipeline master, adapted from Linux sun4i_drv.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"sun4i.h"

static sun4i_display*sun4i_active;

sun4i_display*sun4i_display_get(void){
	if(sun4i_active&&sun4i_active->pipeline.initialized)return sun4i_active;
	return NULL;
}

static int sun4i_display_probe(device*dev){
	sun4i_display*priv;
	if(unlikely(!dev||!(priv=dev->data)))RET(EINVAL);
	if(sun4i_active&&sun4i_active!=priv)RET(EBUSY);
	CHKRET(display_pipeline_init(&priv->pipeline,dev,"sun4i-pipeline"));
	priv->dev=dev,sun4i_active=priv;
	dev_info(dev,"Allwinner display engine display pipeline master");
	return 0;
}

static const of_match sun4i_display_of_match[]={
	{"allwinner,sun4i-a10-display-engine",NULL},
	{"allwinner,sun5i-a10s-display-engine",NULL},
	{"allwinner,sun5i-a13-display-engine",NULL},
	{"allwinner,sun6i-a31-display-engine",NULL},
	{"allwinner,sun6i-a31s-display-engine",NULL},
	{"allwinner,sun7i-a20-display-engine",NULL},
	{"allwinner,sun8i-a23-display-engine",NULL},
	{"allwinner,sun8i-a33-display-engine",NULL},
	{"allwinner,sun8i-a83t-display-engine",NULL},
	{"allwinner,sun8i-h3-display-engine",NULL},
	{"allwinner,sun8i-r40-display-engine",NULL},
	{"allwinner,sun8i-v3s-display-engine",NULL},
	{"allwinner,sun9i-a80-display-engine",NULL},
	{"allwinner,sun20i-d1-display-engine",NULL},
	{"allwinner,sun50i-a64-display-engine",NULL},
	{"allwinner,sun50i-h6-display-engine",NULL},
	{NULL,NULL},
};

static driver sun4i_display_driver={
	.id="sun4i-pipeline",
	.name="Allwinner sun4i display pipeline master",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun4i_display),
	.probe=sun4i_display_probe,
	.of=(of_match*)sun4i_display_of_match,
};

REGISTER_DRIVER(sun4i_display_driver);
