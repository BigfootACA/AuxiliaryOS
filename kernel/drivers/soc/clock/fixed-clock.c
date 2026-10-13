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
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<readable.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>

struct clk_fixed_data{
	char*name;
	uint32_t rate;
	clk_fixed_rate fixed;
	clk_hw*clock;
	clk_provider provider;
};

typedef struct clk_fixed_factor_data{
	char*name;
	clk_fixed_factor factor;
	clk_hw*clock;
	clk_provider provider;
}clk_fixed_factor_data;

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
	.driver={
		.id="clock-fixed",
		.name="Fixed Clock",
		.type=DRIVER_CLOCK,
		.probe=clk_fixed_probe,
		.data_size=sizeof(struct clk_fixed_data),
		.of=clk_fixed_of_match,
	},
	.enable=clk_fixed_enable,
	.disable=clk_fixed_disable,
	.get_rate=clk_fixed_get_rate,
	.get_name=clk_fixed_get_name,
};

REGISTER_DRIVER(clk_fixed);

static int clk_fixed_factor_probe(device*dev){
	clk_fixed_factor_data*data;
	clk*parent;
	uint32_t mult,div;
	int r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	if(of_read_u32(&dev->of,"clock-mult",&mult)!=0||!mult||of_read_u32(&dev->of,"clock-div",&div)!=0||!div)return EINVAL;
	data->name=of_read_string(&dev->of,"clock-output-names",NULL);
	if(!data->name&&!(data->name=strdup(dev->id)))return ENOMEM;
	if(!(parent=clk_get_index(dev,0))){
		r=errno?:EPROBE_DEFER;
		goto fail_name;
	}
	data->clock=clk_fixed_factor_init(
		&data->factor,
		data->name,
		parent->hw,
		mult,
		div,
		0
	);
	clk_put(parent);
	if(!data->clock){
		r=errno?:EINVAL;
		goto fail_name;
	}
	if((r=clk_hw_register(data->clock))!=0)goto fail_name;
	data->provider=(clk_provider){
		.dev=dev,
		.clocks=&data->clock,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&data->provider))!=0)goto fail_clock;
	dev_info(dev,"fixed-factor clock %s (%u/%u)",data->name,mult,div);
	return 0;
fail_clock:
	(void)clk_hw_unregister(data->clock);
fail_name:
	free(data->name);
	data->name=NULL;
	data->clock=NULL;
	return r;
}

static int clk_fixed_factor_remove(device*dev){
	clk_fixed_factor_data*data=dev?dev->data:NULL;
	bool provider_removed=false;
	int r,restore;
	if(unlikely(!data))return EINVAL;
	if(data->provider.registered){
		if((r=clk_provider_unregister(&data->provider))!=0)return r;
		provider_removed=true;
	}
	if(data->clock&&(r=clk_hw_unregister(data->clock))!=0){
		if(provider_removed&&(restore=clk_provider_register(&data->provider))!=0)return restore;
		return r;
	}
	free(data->name);
	data->name=NULL;
	data->clock=NULL;
	memzero(&data->provider,sizeof(data->provider));
	return 0;
}

static of_match clk_fixed_factor_matches[]={
	{"fixed-factor-clock",NULL},
	{NULL,NULL},
};

static driver clk_fixed_factor_driver={
	.id="clock-fixed-factor",
	.name="Fixed-factor clock",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(clk_fixed_factor_data),
	.probe=clk_fixed_factor_probe,
	.remove=clk_fixed_factor_remove,
	.of=clk_fixed_factor_matches,
};

REGISTER_DRIVER(clk_fixed_factor_driver);
