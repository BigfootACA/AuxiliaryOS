/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner TCON TOP routing and clocks, based on Linux sun8i_tcon_top.c.
 */

#define TAG "sun8i-tcon-top"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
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
#include"sun4i.h"

#define TCON_TOP_PORT_SEL 0x1cU
#define TCON_TOP_GATE_SRC 0x20U
#define TCON_TOP_HDMI_SRC_MASK (UINT32_C(3)<<28)
#define TCON_TOP_CLOCK_COUNT 3U

typedef struct tcon_top_variant{
	uint8_t clock_mask;
	const char*name;
}tcon_top_variant;

typedef struct tcon_top_data tcon_top_data;

typedef struct tcon_top_clock{
	clk_hw hw;
	tcon_top_data*data;
	unsigned id;
}tcon_top_clock;

struct tcon_top_data{
	device*dev;
	const tcon_top_variant*variant;
	uintn_t base;
	spinlock lock;
	reset_control*reset;
	clk*bus;
	clk*parents[TCON_TOP_CLOCK_COUNT];
	tcon_top_clock clocks[TCON_TOP_CLOCK_COUNT];
	clk_hw*hws[TCON_TOP_CLOCK_COUNT];
	char names[TCON_TOP_CLOCK_COUNT][32];
	clk_provider provider;
	unsigned registered;
	unsigned registered_mask;
	bool provider_registered;
	bool bus_enabled;
	bool reset_deasserted;
};

static tcon_top_data*active_tcon_top;
static const uint8_t tcon_top_gate_bits[]={20,24,16};
static const char*const tcon_top_parent_names[]={"tcon-tv0","tcon-tv1","dsi"};

static int tcon_top_clock_enable(clk_hw*hw){
	tcon_top_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(unlikely(!c||!c->data||c->id>=TCON_TOP_CLOCK_COUNT))RET(EINVAL);
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+TCON_TOP_GATE_SRC));
	mmio_write32((void*)(c->data->base+TCON_TOP_GATE_SRC),value|BIT(tcon_top_gate_bits[c->id]));
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void tcon_top_clock_disable(clk_hw*hw){
	tcon_top_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(!c||!c->data||c->id>=TCON_TOP_CLOCK_COUNT)return;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+TCON_TOP_GATE_SRC));
	mmio_write32((void*)(c->data->base+TCON_TOP_GATE_SRC),value&~BIT(tcon_top_gate_bits[c->id]));
	spinlock_unlock(&c->data->lock);
}

static int tcon_top_clock_is_enabled(clk_hw*hw){
	tcon_top_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(unlikely(!c||!c->data||c->id>=TCON_TOP_CLOCK_COUNT))RET(EINVAL);
	value=mmio_read32((void*)(c->data->base+TCON_TOP_GATE_SRC));
	return !!(value&BIT(tcon_top_gate_bits[c->id]));
}

static uint64_t tcon_top_clock_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static int64_t tcon_top_clock_round_rate(
	clk_hw*hw,uint64_t rate,uint64_t*parent_rate
){
	(void)hw;
	if(!parent_rate||!rate)return -EINVAL;
	*parent_rate=rate;
	return (int64_t)rate;
}

static int tcon_top_clock_set_rate(
	clk_hw*hw,uint64_t rate,uint64_t parent_rate
){
	(void)hw;
	return rate==parent_rate?0:ENOTSUP;
}

static const clk_ops tcon_top_clock_ops={
	.enable=tcon_top_clock_enable,
	.disable=tcon_top_clock_disable,
	.is_enabled=tcon_top_clock_is_enabled,
	.recalc_rate=tcon_top_clock_rate,
	.round_rate=tcon_top_clock_round_rate,
	.set_rate=tcon_top_clock_set_rate,
};

int sun8i_tcon_top_configure(unsigned mixer,unsigned tcon,bool hdmi){
	tcon_top_data*d=active_tcon_top;
	uint32_t value,shift;
	if(!d)return EPROBE_DEFER;
	if(mixer>1||tcon>3||(hdmi&&(tcon<2||tcon>3)))return EINVAL;
	spinlock_lock(&d->lock);
	value=mmio_read32((void*)(d->base+TCON_TOP_PORT_SEL));
	shift=mixer?4U:0U;
	value=(value&~(UINT32_C(3)<<shift))|(tcon<<shift);
	mmio_write32((void*)(d->base+TCON_TOP_PORT_SEL),value);
	if(hdmi){
		value=mmio_read32((void*)(d->base+TCON_TOP_GATE_SRC));
		value=(value&~TCON_TOP_HDMI_SRC_MASK)|((tcon-1U)<<28);
		mmio_write32((void*)(d->base+TCON_TOP_GATE_SRC),value);
	}
	spinlock_unlock(&d->lock);
	return 0;
}

static int tcon_top_cleanup(tcon_top_data*d){
	int r;
	if(!d)return 0;
	if(active_tcon_top==d)active_tcon_top=NULL;
	if(d->provider_registered){
		if((r=clk_provider_unregister(&d->provider))!=0)return r;
		d->provider_registered=false;
	}
	for(unsigned id=TCON_TOP_CLOCK_COUNT;id--;)
		if(d->registered_mask&BIT(id)){
			if((r=clk_hw_unregister(&d->clocks[id].hw))!=0)return r;
			d->registered_mask&=~BIT(id);
			if(d->registered)d->registered--;
		}
	if(d->bus_enabled)clk_disable_unprepare(d->bus),d->bus_enabled=false;
	if(d->reset_deasserted)
		reset_control_assert(d->reset),d->reset_deasserted=false;
	for(size_t i=0;i<ARRAY_SIZE(d->parents);i++)
		clk_put(d->parents[i]),d->parents[i]=NULL;
	clk_put(d->bus),d->bus=NULL;
	reset_control_put(d->reset),d->reset=NULL;
	return 0;
}

static int tcon_top_probe(device*dev){
	tcon_top_data*d;
	fdt tree;
	int length,r;
	bool invalid=!dev||!(d=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(d->variant=dev->of.match->data)||!dev->res||dev->res->length<0x24;
	if(!invalid)invalid=!(tree=device_get_fdt(dev));
	if(unlikely(invalid))RET(ENODEV);
	if(active_tcon_top&&active_tcon_top!=d)RET(EBUSY);
	d->dev=dev,d->base=dev->res->base;
	spinlock_init(&d->lock);
	if(!(d->reset=reset_control_get(dev,NULL))||!(d->bus=clk_get(dev,"bus"))){
		r=errno?:EPROBE_DEFER;goto fail;
	}
	if((r=reset_control_deassert(d->reset))!=0)goto fail;
	d->reset_deasserted=true;
	if((r=clk_prepare_enable(d->bus))!=0)goto fail;
	d->bus_enabled=true;
	mmio_write32((void*)(d->base+TCON_TOP_PORT_SEL),0);
	mmio_write32((void*)(d->base+TCON_TOP_GATE_SRC),0);
	for(unsigned id=0;id<TCON_TOP_CLOCK_COUNT;id++){
		const char*name;
		if(!(d->variant->clock_mask&BIT(id)))continue;
		if(!(d->parents[id]=clk_get(dev,tcon_top_parent_names[id]))){
			r=errno?:EPROBE_DEFER;goto fail;
		}
		name=fdt_stringlist_get(tree,dev->of.node,"clock-output-names",d->registered,&length);
		if(name&&length>0)strlcpy(d->names[id],name,sizeof(d->names[id]));
		else snprintf(d->names[id],sizeof(d->names[id]),"tcon-top-%u",id);
		d->clocks[id]=(tcon_top_clock){.data=d,.id=id};
		d->clocks[id].hw=(clk_hw){
			.name=d->names[id],
			.ops=&tcon_top_clock_ops,
			.private=&d->clocks[id],
			.flags=CLK_SET_RATE_PARENT,
			.parent_storage=d->parents[id]->hw,
		};
		d->clocks[id].hw.parents=&d->clocks[id].hw.parent_storage;
		d->clocks[id].hw.num_parents=1;
		if((r=clk_hw_register(&d->clocks[id].hw))!=0)goto fail;
		d->hws[id]=&d->clocks[id].hw;
		d->registered_mask|=BIT(id),d->registered++;
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=TCON_TOP_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&d->provider))!=0)goto fail;
	d->provider_registered=true,active_tcon_top=d;
	dev_info(dev,"%s routing/clock controller",d->variant->name);
	return 0;
fail:
	(void)tcon_top_cleanup(d);
	return r;
}

static int tcon_top_remove(device*dev){
	return tcon_top_cleanup(dev?dev->data:NULL);
}

static const tcon_top_variant tcon_top_r40={.clock_mask=BIT(0)|BIT(1)|BIT(2),.name="R40 TCON TOP"};
static const tcon_top_variant tcon_top_d1={.clock_mask=BIT(0)|BIT(2),.name="D1 TCON TOP"};
static const tcon_top_variant tcon_top_h6={.clock_mask=BIT(0),.name="H6 TCON TOP"};

static const of_match tcon_top_matches[]={
	{"allwinner,sun8i-r40-tcon-top",&tcon_top_r40},
	{"allwinner,sun20i-d1-tcon-top",&tcon_top_d1},
	{"allwinner,sun50i-h6-tcon-top",&tcon_top_h6},
	{NULL,NULL},
};

static driver tcon_top_driver={
	.id="sun8i-tcon-top",
	.name="Allwinner TCON TOP",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(tcon_top_data),
	.probe=tcon_top_probe,
	.remove=tcon_top_remove,
	.of=(of_match*)tcon_top_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(tcon_top_driver);
