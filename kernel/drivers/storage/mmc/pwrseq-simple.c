/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Generic MMC power sequencing, adapted from Linux mmc-pwrseq-simple.
 */

#define TAG "mmc-pwrseq-simple"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/mmc.h>
#include<platform.h>

#define MMC_PWRSEQ_MAX_GPIOS 32U

typedef struct mmc_pwrseq_simple{
	device*dev;
	mmc_pwrseq pwrseq;
	clk*ext_clock;
	reset_control*reset;
	gpio_desc**reset_gpios;
	unsigned reset_gpio_count;
	uint32_t post_power_on_delay_ms;
	uint32_t power_off_delay_us;
	bool clock_enabled;
	bool resets_asserted;
}mmc_pwrseq_simple;

static int simple_set_gpio_resets(mmc_pwrseq_simple*simple,bool asserted){
	unsigned changed=0;
	int r;
	if(simple->resets_asserted==asserted)return 0;
	for(;changed<simple->reset_gpio_count;changed++)
		if((r=gpiod_direction_output(simple->reset_gpios[changed],asserted))!=0)
			goto rollback;
	simple->resets_asserted=asserted;
	return 0;
	rollback:
	while(changed)(void)gpiod_direction_output(
		simple->reset_gpios[--changed],!asserted
	);
	return r;
}

static int simple_set_reset(mmc_pwrseq_simple*simple,bool asserted){
	int r;
	if(simple->reset){
		r=asserted?reset_control_assert(simple->reset):
			reset_control_deassert(simple->reset);
		if(!r)simple->resets_asserted=asserted;
		return r;
	}
	return simple_set_gpio_resets(simple,asserted);
}

static int simple_pre_power_on(mmc_pwrseq*pwrseq,mmc_host*host){
	mmc_pwrseq_simple*simple=pwrseq?pwrseq->private:NULL;
	int r;
	(void)host;
	if(unlikely(!simple))return EINVAL;
	if(simple->ext_clock&&!simple->clock_enabled){
		if((r=clk_prepare_enable(simple->ext_clock))!=0)return r;
		simple->clock_enabled=true;
	}
	/* Reset controllers may retain firmware state, so reproduce Linux's
	* deassert/assert pulse before the host applies power. */
	if(simple->reset){
		if((r=simple_set_reset(simple,false))!=0)goto disable_clock;
	}
	if((r=simple_set_reset(simple,true))!=0)goto disable_clock;
	return 0;
	disable_clock:
	if(simple->clock_enabled){
		clk_disable_unprepare(simple->ext_clock);
		simple->clock_enabled=false;
	}
	return r;
}

static int simple_post_power_on(mmc_pwrseq*pwrseq,mmc_host*host){
	mmc_pwrseq_simple*simple=pwrseq?pwrseq->private:NULL;
	int r;
	(void)host;
	if(unlikely(!simple))return EINVAL;
	if((r=simple_set_reset(simple,false))!=0)return r;
	if(simple->post_power_on_delay_ms)msleep(simple->post_power_on_delay_ms);
	return 0;
}

static int simple_power_off(mmc_pwrseq*pwrseq,mmc_host*host){
	mmc_pwrseq_simple*simple=pwrseq?pwrseq->private:NULL;
	int r;
	(void)host;
	if(unlikely(!simple))return EINVAL;
	if((r=simple_set_reset(simple,true))!=0)return r;
	if(simple->power_off_delay_us)usleep(simple->power_off_delay_us);
	if(simple->clock_enabled){
		clk_disable_unprepare(simple->ext_clock);
		simple->clock_enabled=false;
	}
	return 0;
}

static const mmc_pwrseq_ops simple_ops={
	.pre_power_on=simple_pre_power_on,
	.post_power_on=simple_post_power_on,
	.power_off=simple_power_off,
};

static void simple_release_resources(mmc_pwrseq_simple*simple){
	if(!simple)return;
	if(simple->clock_enabled){
		clk_disable_unprepare(simple->ext_clock);
		simple->clock_enabled=false;
	}
	for(unsigned i=0;i<simple->reset_gpio_count;i++){
		gpiod_put(simple->reset_gpios[i]);
		simple->reset_gpios[i]=NULL;
	}
	free(simple->reset_gpios),simple->reset_gpios=NULL;
	simple->reset_gpio_count=0;
	if(simple->reset)reset_control_put(simple->reset),simple->reset=NULL;
	if(simple->ext_clock)clk_put(simple->ext_clock),simple->ext_clock=NULL;
}

static int simple_get_reset_gpios(mmc_pwrseq_simple*simple){
	fdt tree=of_node_get_fdt(&simple->dev->of);
	int count,r;
	if(unlikely(!tree))return ENODEV;
	if(!fdt_getprop(tree,simple->dev->of.node,"reset-gpios",NULL))return 0;
	count=of_count_phandle_with_args(&simple->dev->of,"reset-gpios","#gpio-cells");
	if(count<0)return EINVAL;
	if(!count||count>(int)MMC_PWRSEQ_MAX_GPIOS)return E2BIG;
	if(unlikely(!(simple->reset_gpios=zalloc(
	(size_t)count*sizeof(*simple->reset_gpios)))))return ENOMEM;
	for(int i=0;i<count;i++){
		gpio_desc*gpio=gpiod_get_index(simple->dev,"reset",(unsigned)i,0);
		if(!gpio){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		simple->reset_gpios[simple->reset_gpio_count++]=gpio;
		if((r=gpiod_request(gpio,"mmc-pwrseq-reset"))!=0){
			gpiod_put(gpio);
			simple->reset_gpios[--simple->reset_gpio_count]=NULL;
			goto fail;
		}
		if((r=gpiod_direction_output(gpio,true))!=0)goto fail;
	}
	simple->resets_asserted=true;
	return 0;
	fail:
	return r;
}

static int simple_read_optional_u32(device*dev,const char*name,uint32_t*value){
	fdt tree;
	const fdt32_t*property;
	int length=0;
	if(unlikely(!dev||!name||!value||!(tree=of_node_get_fdt(&dev->of))))
		return EINVAL;
	*value=0;
	property=fdt_getprop(tree,dev->of.node,name,&length);
	if(!property)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length!=(int)sizeof(*property))return EINVAL;
	*value=fdt32_to_cpu(*property);
	return 0;
}

static int simple_probe(device*dev){
	mmc_pwrseq_simple*simple=dev?dev->data:NULL;
	int r;
	if(unlikely(!dev||!simple))return EINVAL;
	memzero(simple,sizeof(*simple));
	simple->dev=dev;
	simple->ext_clock=clk_get_optional(dev,"ext_clock");
	if(!simple->ext_clock&&errno)return errno;
	simple->reset=reset_control_get_optional(dev,NULL);
	if(!simple->reset&&errno){
		r=errno;
		goto fail;
	}
	if(!simple->reset&&((r=simple_get_reset_gpios(simple))!=0))goto fail;
	if(simple->reset&&(r=simple_set_reset(simple,true))!=0)goto fail;
	if((r=simple_read_optional_u32(dev,"post-power-on-delay-ms",&simple->post_power_on_delay_ms))!=0)goto fail;
	if((r=simple_read_optional_u32(dev,"power-off-delay-us",&simple->power_off_delay_us))!=0)goto fail;
	simple->pwrseq=(mmc_pwrseq){
		.dev=dev,
		.ops=&simple_ops,
		.private=simple,
	};
	if((r=mmc_pwrseq_register(&simple->pwrseq))!=0)goto fail;
	dev_info(
		dev,"MMC power sequence with %u reset GPIO%s%s",
		simple->reset_gpio_count,simple->reset_gpio_count==1?"":"s",simple->ext_clock?" and external clock":""
	);
	return 0;
	fail:
	simple_release_resources(simple);
	return r;
}

static int simple_remove(device*dev){
	mmc_pwrseq_simple*simple=dev?dev->data:NULL;
	int r;
	if(unlikely(!simple))return EINVAL;
	if(simple->pwrseq.registered&&(r=mmc_pwrseq_unregister(&simple->pwrseq))!=0)return r;
	if((r=simple_set_reset(simple,true))!=0)return r;
	simple_release_resources(simple);
	return 0;
}

static const of_match simple_matches[]={
	{"mmc-pwrseq-simple",NULL},{NULL,NULL},
};

static driver simple_driver={
	.id="mmc-pwrseq-simple",
	.name="Simple MMC power sequence",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(mmc_pwrseq_simple),
	.probe=simple_probe,
	.remove=simple_remove,
	.of=(of_match*)simple_matches,
};

REGISTER_DRIVER(simple_driver);
