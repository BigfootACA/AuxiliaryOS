/* SPDX-License-Identifier: GPL-2.0-only */
/* Clock/reset-only DWC3 OF glue, adapted from Linux mainline. */

#define TAG "dwc3-of-simple"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<platform.h>

typedef struct dwc3_of_simple{
	device*dev;
	clk**clocks;
	reset_control**resets;
	unsigned clock_count;
	unsigned clocks_enabled;
	unsigned reset_count;
}dwc3_of_simple;

static void dwc3_simple_release(dwc3_of_simple*simple){
	if(!simple)return;
	for(unsigned i=simple->clock_count;i>0;i--){
		clk*clock=simple->clocks[i-1];
		if(!clock)continue;
		if(simple->clocks_enabled>=i)clk_disable_unprepare(clock);
		clk_put(clock);
		simple->clocks[i-1]=NULL;
	}
	simple->clocks_enabled=0;
	simple->clock_count=0;
	free(simple->clocks);
	simple->clocks=NULL;
	for(unsigned i=simple->reset_count;i>0;i--){
		reset_control*reset=simple->resets[i-1];
		if(!reset)continue;
		(void)reset_control_assert(reset);
		reset_control_put(reset);
		simple->resets[i-1]=NULL;
	}
	simple->reset_count=0;
	free(simple->resets);
	simple->resets=NULL;
}

static int dwc3_simple_probe(device*dev){
	dwc3_of_simple*simple;
	int clocks,resets,r;
	if(!dev||!(simple=dev->data))return EINVAL;
	memzero(simple,sizeof(*simple));
	simple->dev=dev;
	resets=of_count_phandle_with_args(&dev->of,"resets","#reset-cells");
	if(resets==-ENOENT)resets=0;
	else if(resets<0)return -resets;
	if((size_t)resets>SIZE_MAX/sizeof(*simple->resets))return EOVERFLOW;
	if(resets){
		simple->resets=zalloc((size_t)resets*sizeof(*simple->resets));
		if(!simple->resets)return ENOMEM;
	}
	for(int i=0;i<resets;i++){
		simple->resets[i]=reset_control_get_index(dev,(unsigned)i);
		if(!simple->resets[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		simple->reset_count++;
	}
	for(unsigned i=0;i<simple->reset_count;i++)
		if((r=reset_control_deassert(simple->resets[i]))!=0)goto fail;
	clocks=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
	if(clocks==-ENOENT)clocks=0;
	else if(clocks<0){
		r=-clocks;
		goto fail;
	}
	if((size_t)clocks>SIZE_MAX/sizeof(*simple->clocks)){
		r=EOVERFLOW;
		goto fail;
	}
	if(clocks){
		simple->clocks=zalloc((size_t)clocks*sizeof(*simple->clocks));
		if(!simple->clocks){
			r=ENOMEM;
			goto fail;
		}
	}
	for(int i=0;i<clocks;i++){
		simple->clocks[i]=clk_get_index(dev,(unsigned)i);
		if(!simple->clocks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		simple->clock_count++;
		if((r=clk_prepare_enable(simple->clocks[i]))!=0)goto fail;
		simple->clocks_enabled++;
	}
	dev_info(dev,"DWC3 simple glue enabled %u clocks and %u resets",simple->clock_count,simple->reset_count);
	return 0;
fail:
	dwc3_simple_release(simple);
	return r;
}

static int dwc3_simple_remove(device*dev){
	dwc3_of_simple*simple=dev?dev->data:NULL;
	if(!simple)return EINVAL;
	dwc3_simple_release(simple);
	return 0;
}

static const of_match dwc3_simple_of_match[]={
	{"rockchip,rk3399-dwc3",NULL},
	{"sprd,sc9860-dwc3",NULL},
	{"allwinner,sun50i-h6-dwc3",NULL},
	{"hisilicon,hi3670-dwc3",NULL},
	{"hisilicon,hi3798mv200-dwc3",NULL},
	{"intel,keembay-dwc3",NULL},
	{NULL,NULL},
};

static driver dwc3_simple_driver={
	.id="dwc3-of-simple",
	.name="Simple DWC3 OF glue",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(dwc3_of_simple),
	.probe=dwc3_simple_probe,
	.remove=dwc3_simple_remove,
	.of=(of_match*)dwc3_simple_of_match,
	.features={
		.translatable=true,
	},
};

REGISTER_DRIVER(dwc3_simple_driver);
