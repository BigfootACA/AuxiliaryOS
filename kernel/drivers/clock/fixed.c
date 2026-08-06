/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Fixed clock driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<readable.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>

struct clk_fixed_data{
	char*name;
	uint32_t rate;
	clk_fixed_rate fixed;
	clk_hw*clock;
	clk_provider provider;
};

static int clk_fixed_get_rate(device*dev,uint64_t id,uint64_t*out){
	struct clk_fixed_data*data;
	if(unlikely(!dev||!dev->driver||!(data=dev->data)))RET(EINVAL);
	if(unlikely(id!=0))RET(ENOTSUP);
	if(likely(out))*out=data->rate;
	return 0;
}

static const char*clk_fixed_get_name(device*dev,uint64_t id){
	struct clk_fixed_data*data;
	if(unlikely(!dev||!dev->driver||!(data=dev->data)))EPRET(EINVAL);
	if(unlikely(id!=0))EPRET(ENOTSUP);
	return data->name;
}

static int clk_fixed_enable(device*dev,uint64_t id){
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(id!=0))RET(ENOTSUP);
	return 0;
}

static int clk_fixed_disable(device*dev,uint64_t id){
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(id!=0))RET(ENOTSUP);
	return 0;
}

static int clk_fixed_probe(device*dev){
	char buff[64];
	struct clk_fixed_data*data;
	if(unlikely(!dev||!dev->driver||!(data=dev->data)))RET(EINVAL);
	if(unlikely(!device_get_fdt_locked(dev)))RET(ENODEV);
	data->name=of_read_string(&dev->of,"clock-output-names",NULL);
	if(!data->name)data->name=strdup(dev->id);
	of_read_u32(&dev->of,"clock-frequency",&data->rate);
	data->clock=clk_fixed_rate_init(&data->fixed,data->name,data->rate);
	if(unlikely(!data->clock))return errno?:EINVAL;
	CHKRET(clk_hw_register(data->clock));
	data->provider.dev=dev;
	data->provider.clocks=&data->clock;
	data->provider.num_clocks=1;
	data->provider.clock_cells=0;
	if(unlikely(clk_provider_register(&data->provider)!=0)){
		clk_hw_unregister(data->clock);
		return errno?:EINVAL;
	}
	dev_info(
		dev,"fixed clock %s rate %s",data->name,
		readable_float_hz(buff,data->rate)
	);
	return 0;
}

static of_match clk_fixed_of_match[]={
	{"fixed-clock",NULL},
	{NULL,NULL},
};

static clock_driver clk_fixed={
	.driver = {
		.id        = "clock-fixed",
		.name      = "Fixed Clock",
		.type      = DRIVER_CLOCK,
		.probe     = clk_fixed_probe,
		.data_size = sizeof(struct clk_fixed_data),
		.of        = clk_fixed_of_match,
	},
	.enable = clk_fixed_enable,
	.disable = clk_fixed_disable,
	.get_rate = clk_fixed_get_rate,
	.get_name = clk_fixed_get_name,
};

REGISTER_DRIVER(clk_fixed);
