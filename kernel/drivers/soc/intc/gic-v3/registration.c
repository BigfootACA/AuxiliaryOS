/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gic-v3"
#include"gic-v3-internal.h"

static const char gic_v3_name[]="ARM GICv3/v4";
static const of_match gic_v3_of_match[]={
	{"arm,gic-v3",gic_v3_name},
	{NULL,NULL},
};

static driver gic_v3_driver={
	.id="arm-gic-v3",
	.name="ARM Generic Interrupt Controller v3/v4",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v3),
	.probe=gic_v3_probe,
	.of=(of_match*)gic_v3_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(gic_v3_driver);
