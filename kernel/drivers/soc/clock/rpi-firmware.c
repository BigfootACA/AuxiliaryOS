/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Raspberry Pi firmware clock DT provider.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>

#define RPI_FW_CLOCK_COUNT 32U

typedef struct rpi_fw_clocks{
	clk_fixed_rate fixed[RPI_FW_CLOCK_COUNT];
	clk_hw*hws[RPI_FW_CLOCK_COUNT];
	char names[RPI_FW_CLOCK_COUNT][24];
	clk_provider provider;
}rpi_fw_clocks;

static uint64_t rpi_fw_clock_rate(unsigned id){
	switch(id){
		case 4: return 500000000;  /* CORE/HVS */
		case 13:
		case 14:return 108000000;  /* HDMI and BVB */
		default:return 250000000;
	}
}

static int rpi_fw_clock_probe(device*dev){
	rpi_fw_clocks*d;
	if(unlikely(!dev||!(d=dev->data)))RET(EINVAL);
	for(unsigned i=0;i<RPI_FW_CLOCK_COUNT;i++){
		snprintf(d->names[i],sizeof(d->names[i]),"rpi-fw-%u",i);
		d->hws[i]=clk_fixed_rate_init(
			&d->fixed[i],d->names[i],rpi_fw_clock_rate(i)
		);
		if(!d->hws[i])return errno?:ENOMEM;
		CHKRET(clk_hw_register(d->hws[i]));
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=RPI_FW_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	CHKRET(clk_provider_register(&d->provider));
	dev_info(dev,"Raspberry Pi firmware clock provider with %u clocks",RPI_FW_CLOCK_COUNT);
	return 0;
}

static const of_match rpi_fw_clock_of_match[]={
	{"raspberrypi,firmware-clocks",NULL},
	{NULL,NULL},
};

static driver rpi_fw_clock_driver={
	.id="rpi-firmware-clocks",
	.name="Raspberry Pi firmware clocks",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(rpi_fw_clocks),
	.probe=rpi_fw_clock_probe,
	.of=(of_match*)rpi_fw_clock_of_match,
};

REGISTER_DRIVER(rpi_fw_clock_driver);
