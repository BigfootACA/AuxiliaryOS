/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * BCM2711 HDMI DVP clock and reset provider, based on Linux.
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
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>

#define DVP_SW_INIT 0x04
#define DVP_MISC_CONFIG 0x08
#define DVP_CLOCK_COUNT 2
#define DVP_RESET_COUNT 6

typedef struct bcm_dvp bcm_dvp;
typedef struct bcm_dvp_clock{
	clk_hw hw;
	bcm_dvp*data;
	unsigned id;
}bcm_dvp_clock;

struct bcm_dvp{
	uintn_t base;
	spinlock lock;
	clk*parent;
	bcm_dvp_clock clocks[DVP_CLOCK_COUNT];
	clk_hw*hws[DVP_CLOCK_COUNT];
	char names[DVP_CLOCK_COUNT][24];
	clk_provider provider;
	reset_controller resets;
};

static int bcm_dvp_clock_enable(clk_hw*hw){
	bcm_dvp_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(unlikely(!c||!c->data||c->id>=DVP_CLOCK_COUNT))RET(EINVAL);
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+DVP_MISC_CONFIG));
	mmio_write32((void*)(c->data->base+DVP_MISC_CONFIG),value&~BIT(3+c->id));
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void bcm_dvp_clock_disable(clk_hw*hw){
	bcm_dvp_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(unlikely(!c||!c->data||c->id>=DVP_CLOCK_COUNT))return;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+DVP_MISC_CONFIG));
	mmio_write32((void*)(c->data->base+DVP_MISC_CONFIG),value|BIT(3+c->id));
	spinlock_unlock(&c->data->lock);
}

static int bcm_dvp_clock_is_enabled(clk_hw*hw){
	bcm_dvp_clock*c=hw?hw->private:NULL;
	if(unlikely(!c||!c->data||c->id>=DVP_CLOCK_COUNT))RET(EINVAL);
	return !(mmio_read32((void*)(c->data->base+DVP_MISC_CONFIG))&BIT(3+c->id));
}

static uint64_t bcm_dvp_clock_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate?:108000000;
}

static const clk_ops bcm_dvp_clock_ops={
	.enable=bcm_dvp_clock_enable,
	.disable=bcm_dvp_clock_disable,
	.is_enabled=bcm_dvp_clock_is_enabled,
	.recalc_rate=bcm_dvp_clock_rate,
};

static int bcm_dvp_reset_update(reset_controller*controller,uint32_t id,bool asserted){
	bcm_dvp*d=controller?controller->private:NULL;
	uint32_t value;
	if(unlikely(!d||id>=DVP_RESET_COUNT))RET(EINVAL);
	spinlock_lock(&d->lock);
	value=mmio_read32((void*)(d->base+DVP_SW_INIT));
	if(asserted)value|=BIT(id);
	else value&=~BIT(id);
	mmio_write32((void*)(d->base+DVP_SW_INIT),value);
	spinlock_unlock(&d->lock);
	return 0;
}

static int bcm_dvp_reset_assert(reset_controller*c,uint32_t id){
	return bcm_dvp_reset_update(c,id,true);
}

static int bcm_dvp_reset_deassert(reset_controller*c,uint32_t id){
	return bcm_dvp_reset_update(c,id,false);
}

static int bcm_dvp_reset_status(reset_controller*controller,uint32_t id){
	bcm_dvp*d=controller?controller->private:NULL;
	if(unlikely(!d||id>=DVP_RESET_COUNT))RET(EINVAL);
	return !!(mmio_read32((void*)(d->base+DVP_SW_INIT))&BIT(id));
}

static const reset_controller_ops bcm_dvp_reset_ops={
	.assert_reset=bcm_dvp_reset_assert,
	.deassert_reset=bcm_dvp_reset_deassert,
	.status=bcm_dvp_reset_status,
};

static int bcm_dvp_probe(device*dev){
	bcm_dvp*d;
	unsigned i;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x10))RET(ENODEV);
	d->base=dev->res->base;
	spinlock_init(&d->lock);
	d->parent=clk_get(dev,NULL);
	if(!d->parent)RET(errno?:EPROBE_DEFER);
	for(i=0;i<DVP_CLOCK_COUNT;i++){
		snprintf(d->names[i],sizeof(d->names[i]),"hdmi%u-108MHz",i);
		d->clocks[i]=(bcm_dvp_clock){.data=d,.id=i};
		d->clocks[i].hw=(clk_hw){
			.name=d->names[i],
			.ops=&bcm_dvp_clock_ops,
			.private=&d->clocks[i],
			.parent_storage=d->parent->hw,
		};
		d->clocks[i].hw.parents=&d->clocks[i].hw.parent_storage;
		d->clocks[i].hw.num_parents=1;
		CHKRET(clk_hw_register(&d->clocks[i].hw));
		d->hws[i]=&d->clocks[i].hw;
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=DVP_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	CHKRET(clk_provider_register(&d->provider));
	d->resets=(reset_controller){
		.dev=dev,
		.ops=&bcm_dvp_reset_ops,
		.count=DVP_RESET_COUNT,
		.private=d,
	};
	CHKRET(reset_controller_register(&d->resets));
	dev_info(dev,"BCM2711 DVP clock/reset controller");
	return 0;
}

static of_match bcm_dvp_of_match[]={
	{"brcm,brcm2711-dvp",NULL},
	{NULL,NULL},
};

static driver bcm_dvp_driver={
	.id="bcm2711-dvp",
	.name="BCM2711 DVP clock/reset",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(bcm_dvp),
	.probe=bcm_dvp_probe,
	.of=bcm_dvp_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(bcm_dvp_driver);
