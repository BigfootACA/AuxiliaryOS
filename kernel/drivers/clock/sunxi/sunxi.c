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
#include<stdio.h>
#include<libfdt.h>
#include<readable.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/mmio.h>

struct clk_sunxi_data;

struct clk_sunxi_hw{
	clk_hw hw;
	struct clk_sunxi_data*data;
	unsigned id;
};

struct clk_sunxi_data{
	char*name;
	uint32_t rate;
	uintn_t base;
	bool rtc;
	spinlock lock;
	struct clk_sunxi_hw clocks[128];
	clk_hw*hws[128];
	char names[128][32];
	uint64_t rates[128];
	bool enabled[128];
	clk_provider provider;
};

static bool sunxi_clock_gate(struct clk_sunxi_data*d,unsigned id,
	unsigned*offset,unsigned*bit){
	static const uint8_t ahb1_bits[]={
		5,6,8,9,10,13,14,17,18,19,20,21,23,24,25,26,27,28,29,30,31,
	};
	if(d->rtc){
		if(id==3){*offset=0x28,*bit=0;return true;}
		if(id==4){*offset=0x28,*bit=1;return true;}
		if(id==5){*offset=0x28,*bit=2;return true;}
		if(id==7){*offset=0x28,*bit=4;return true;}
		if(id==9){*offset=0x28,*bit=6;return true;}
		if(id==11){*offset=0x54,*bit=31;return true;}
		return false;
	}
	if(id>=20&&id<=40){*offset=0x60,*bit=ahb1_bits[id-20];return true;}
	if(id>=41&&id<=51){*offset=0x64,*bit=(unsigned[]){0,3,4,5,8,9,11,12,20,21,22}[id-41];return true;}
	if(id>=52&&id<=58){*offset=0x68,*bit=(unsigned[]){0,1,5,8,12,13,14}[id-52];return true;}
	if(id>=59&&id<=61){*offset=0x6c,*bit=id-59;return true;}
	if(id>=62&&id<=66){*offset=0x6c,*bit=id-62+16;return true;}
	if(id==67){*offset=0x70,*bit=0;return true;}
	if(id==68){*offset=0x70,*bit=7;return true;}
	if(id==82||id==83){*offset=id==82?0xa0:0xa4,*bit=31;return true;}
	if(id>=88&&id<=91){*offset=0xcc,*bit=id-88+8;return true;}
	if(id>=92&&id<=95){*offset=0xcc,*bit=id-92+16;return true;}
	return false;
}

static void sunxi_clock_reset_deassert(struct clk_sunxi_data*d,unsigned id){
	static const uint8_t ahb1_bits[]={
		5,6,8,9,10,13,14,17,18,19,20,21,23,24,25,26,27,28,29,30,31,
	};
	unsigned offset=0,bit=0;
	if(d->rtc){
		if(id==4)offset=0xb0,bit=1;
		else if(id==5)offset=0xb0,bit=2;
		else if(id==7)offset=0xb0,bit=4;
		else if(id==9)offset=0xb0,bit=6;
	}else if(id>=20&&id<=40)offset=0x2c0,bit=ahb1_bits[id-20];
	else if(id>=41&&id<=51)
		offset=0x2c4,bit=(unsigned[]){0,3,4,5,8,9,11,12,20,21,22}[id-41];
	else if(id==52)offset=0x2d0,bit=0;
	else if(id==53)offset=0x2d0,bit=1;
	else if(id==55)offset=0x2d0,bit=8;
	else if(id>=56&&id<=58)offset=0x2d0,bit=id-56+12;
	else if(id>=59&&id<=61)offset=0x2d8,bit=id-59;
	else if(id>=62&&id<=66)offset=0x2d8,bit=id-62+16;
	if(!offset)return;
	mmio_write32((void*)(d->base+offset),
		mmio_read32((void*)(d->base+offset))|BIT(bit));
}

static uint64_t sunxi_hw_rate(clk_hw*hw,uint64_t parent_rate){
	struct clk_sunxi_hw*c=hw?hw->private:NULL;
	(void)parent_rate;
	return c&&c->data?c->data->rates[c->id]:0;
}

static int sunxi_hw_enable(clk_hw*hw){
	struct clk_sunxi_hw*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(!c||!c->data)return EINVAL;
	spinlock_lock(&c->data->lock);
	if(sunxi_clock_gate(c->data,c->id,&offset,&bit)){
		value=mmio_read32((void*)(c->data->base+offset));
		mmio_write32((void*)(c->data->base+offset),value|BIT(bit));
		sunxi_clock_reset_deassert(c->data,c->id);
	}
	c->data->enabled[c->id]=true;
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void sunxi_hw_disable(clk_hw*hw){
	struct clk_sunxi_hw*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(!c||!c->data)return;
	spinlock_lock(&c->data->lock);
	if(sunxi_clock_gate(c->data,c->id,&offset,&bit)){
		value=mmio_read32((void*)(c->data->base+offset));
		mmio_write32((void*)(c->data->base+offset),value&~BIT(bit));
	}
	c->data->enabled[c->id]=false;
	spinlock_unlock(&c->data->lock);
}

static int sunxi_hw_is_enabled(clk_hw*hw){
	struct clk_sunxi_hw*c=hw?hw->private:NULL;
	unsigned offset,bit;
	if(!c||!c->data)return EINVAL;
	if(!sunxi_clock_gate(c->data,c->id,&offset,&bit))return c->data->enabled[c->id];
	return !!(mmio_read32((void*)(c->data->base+offset))&BIT(bit));
}

static const clk_ops sunxi_hw_ops={
	.enable=sunxi_hw_enable,.disable=sunxi_hw_disable,
	.is_enabled=sunxi_hw_is_enabled,.recalc_rate=sunxi_hw_rate,
};

static uint64_t sunxi_clock_rate(unsigned id){
	/* H3's peripheral gates are all driven from the 24 MHz oscillator.
	 * Keep the provider usable before a full CCU rate tree is available;
	 * consumers can still prepare/enable their gates and get a sane rate. */
	if(id==14)return 1008000000ULL;
	if(id==62||id==63||id==64||id==65)return 24000000ULL;
	if(id==59||id==60||id==61)return 24000000ULL;
	if(id==82||id==83)return 24000000ULL;
	return 24000000ULL;
}

static int clk_sunxi_get_rate(device*dev,uint64_t id,uint64_t*out){
	struct clk_sunxi_data*d;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)||id>=128||!out))RET(EINVAL);
	*out=d->rates[id];
	return 0;
}

static const char*clk_sunxi_get_name(device*dev,uint64_t id){
	struct clk_sunxi_data*d;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)||id>=128))EPRET(EINVAL);
	return d->names[id];
}

static int clk_sunxi_enable(device*dev,uint64_t id){
	struct clk_sunxi_data*d;
	if(unlikely(!dev||!(d=dev->data)||id>=128))RET(EINVAL);
	return sunxi_hw_enable(&d->clocks[id].hw);
}

static int clk_sunxi_disable(device*dev,uint64_t id){
	struct clk_sunxi_data*d;
	if(unlikely(!dev||!(d=dev->data)||id>=128))RET(EINVAL);
	sunxi_hw_disable(&d->clocks[id].hw);
	return 0;
}

static int clk_sunxi_probe(device*dev){
	struct clk_sunxi_data*data;
	unsigned i;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(!(data=dev->data)))RET(EINVAL);
	if(unlikely(!of_node_get_fdt(&dev->of)||!dev->res||dev->res->length<0x100))
		RET(ENODEV);
	data->base=dev->res->base;
	spinlock_init(&data->lock);
	data->rtc=dev->of.match&&dev->of.match->compatible&&
		strcmp(dev->of.match->compatible,"allwinner,sun8i-h3-r-ccu")==0;
	/* Expose each H3 CCU index through the generic clock framework.  The
	 * provider deliberately models the gates as fixed-rate clocks until the
	 * SoC-specific PLL table is needed by a consumer. */
	for(i=0;i<ARRAYLEN(data->hws);i++){
		snprintf(data->names[i],sizeof(data->names[i]),"%s-%u",dev->id,i);
		data->rates[i]=sunxi_clock_rate(i);
		data->clocks[i]=(struct clk_sunxi_hw){.data=data,.id=i};
		data->clocks[i].hw=(clk_hw){
			.name=data->names[i],.ops=&sunxi_hw_ops,.private=&data->clocks[i],
		};
		data->hws[i]=&data->clocks[i].hw;
		if(clk_hw_register(data->hws[i]))return errno?:EIO;
	}
	data->provider=(clk_provider){
		.dev=dev,.clocks=data->hws,.num_clocks=ARRAYLEN(data->hws),
		.clock_cells=1,.xlate=clk_provider_simple_xlate,
	};
	if(clk_provider_register(&data->provider))return errno?:EIO;
	return 0;
}

static of_match clk_sunxi_of_match[]={
	{"allwinner,sun8i-h3-ccu",NULL},
	{"allwinner,sun8i-h3-r-ccu",NULL},
	{"allwinner,suniv-f1c100s-ccu",NULL},
	{"allwinner,suniv-f1c200s-ccu",NULL},
	{NULL,NULL},
};

static clock_driver clk_sunxi={
	.driver = {
		.id        = "clock-sunxi",
		.name      = "Allwinner CCU Clock",
		.type      = DRIVER_CLOCK,
		.probe     = clk_sunxi_probe,
		.data_size = sizeof(struct clk_sunxi_data),
		.of        = clk_sunxi_of_match,
		.features  = {.mmio=true,.translatable=true},
	},
	.enable = clk_sunxi_enable,
	.disable = clk_sunxi_disable,
	.get_rate = clk_sunxi_get_rate,
	.get_name = clk_sunxi_get_name,
};

REGISTER_DRIVER(clk_sunxi);
