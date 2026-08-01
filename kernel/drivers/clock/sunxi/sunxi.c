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

struct clk_sunxi_data{
	char*name;
	uint32_t rate;
};

static int clk_sunxi_get_rate(device*dev,uint64_t id,uint64_t*out){
	(void)id;
	if(unlikely(!dev||!dev->driver||!dev->data))RET(EINVAL);
	if(out)*out=0;
	RET(ENOTSUP);
}

static const char*clk_sunxi_get_name(device*dev,uint64_t id){
	(void)id;
	if(unlikely(!dev||!dev->driver||!dev->data))EPRET(EINVAL);
	EPRET(ENOTSUP);
}

static int clk_sunxi_enable(device*dev,uint64_t id){
	(void)id;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	RET(ENOTSUP);
}

static int clk_sunxi_disable(device*dev,uint64_t id){
	(void)id;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	RET(ENOTSUP);
}

static int clk_sunxi_probe(device*dev){
	struct clk_sunxi_data*data;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(!(data=dev->data)))RET(EINVAL);
	if(unlikely(!device_get_fdt(dev)))RET(ENODEV);
	return 0;
}

static clock_driver clk_sunxi={
	.driver = {
		.id        = "clock-sunxi",
		.name      = "Allwinner CCU Clock",
		.type      = DRIVER_CLOCK,
		.probe     = clk_sunxi_probe,
		.data_size = sizeof(struct clk_sunxi_data),
		.of        = (of_match[]){
			{ "allwinner,suniv-f1c100s-ccu", NULL/*&ccu_suniv_f1c100s*/ },
			{ "allwinner,suniv-f1c200s-ccu", NULL/*&ccu_suniv_f1c100s*/ },
			{NULL,NULL}
		},
	},
	.enable = clk_sunxi_enable,
	.disable = clk_sunxi_disable,
	.get_rate = clk_sunxi_get_rate,
	.get_name = clk_sunxi_get_name,
};

REGISTER_DRIVER(clk_sunxi);
