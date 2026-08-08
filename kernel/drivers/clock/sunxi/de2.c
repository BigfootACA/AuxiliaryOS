/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner DE2 clock/reset controller, based on Linux ccu-sun8i-de2.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/reset.h>

#define DE2_CLOCK_COUNT 11
#define DE2_RESET_COUNT 4

typedef struct de2_clock_data de2_clock_data;
typedef struct de2_clock{
	clk_hw hw;
	de2_clock_data*data;
	unsigned id;
}de2_clock;

struct de2_clock_data{
	uintn_t base;
	spinlock lock;
	clk*bus_parent,*mod_parent;
	de2_clock clocks[6];
	clk_hw*hws[DE2_CLOCK_COUNT];
	char names[6][24];
	clk_provider provider;
	reset_controller resets;
};

static const uint8_t de2_ids[]={0,1,2,6,7,8};

static bool de2_clock_location(unsigned id,unsigned*offset,unsigned*bit){
	if(id<=2)*offset=0x04,*bit=id;
	else if(id>=6&&id<=8)*offset=0x00,*bit=id-6;
	else return false;
	return true;
}

static int de2_clock_enable(clk_hw*hw){
	de2_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(unlikely(!c||!c->data||!de2_clock_location(c->id,&offset,&bit)))
		RET(EINVAL);
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+offset));
	mmio_write32((void*)(c->data->base+offset),value|BIT(bit));
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void de2_clock_disable(clk_hw*hw){
	de2_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(unlikely(!c||!c->data||!de2_clock_location(c->id,&offset,&bit)))return;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+offset));
	mmio_write32((void*)(c->data->base+offset),value&~BIT(bit));
	spinlock_unlock(&c->data->lock);
}

static int de2_clock_is_enabled(clk_hw*hw){
	de2_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	if(unlikely(!c||!c->data||!de2_clock_location(c->id,&offset,&bit)))
		RET(EINVAL);
	return !!(mmio_read32((void*)(c->data->base+offset))&BIT(bit));
}

static uint64_t de2_clock_rate(clk_hw*hw,uint64_t parent_rate){
	de2_clock*c=hw?hw->private:NULL;
	uint32_t divider;
	if(!c||!c->data)return 0;
	if(c->id<=2)return parent_rate;
	divider=(mmio_read32((void*)(c->data->base+0x0c))>>((c->id-6)*4))&0xf;
	return parent_rate/(divider+1);
}

static const clk_ops de2_clock_ops={
	.enable=de2_clock_enable,.disable=de2_clock_disable,
	.is_enabled=de2_clock_is_enabled,.recalc_rate=de2_clock_rate,
};

static int de2_reset_update(reset_controller*controller,uint32_t id,bool asserted){
	de2_clock_data*d=controller?controller->private:NULL;
	uint32_t value;
	if(unlikely(!d||id>=DE2_RESET_COUNT||id==1))RET(EINVAL);
	spinlock_lock(&d->lock);
	value=mmio_read32((void*)(d->base+0x08));
	if(asserted)value&=~BIT(id);
	else value|=BIT(id);
	mmio_write32((void*)(d->base+0x08),value);
	spinlock_unlock(&d->lock);
	return 0;
}

static int de2_reset_assert(reset_controller*c,uint32_t id){
	return de2_reset_update(c,id,true);
}

static int de2_reset_deassert(reset_controller*c,uint32_t id){
	return de2_reset_update(c,id,false);
}

static int de2_reset_status(reset_controller*controller,uint32_t id){
	de2_clock_data*d=controller?controller->private:NULL;
	if(unlikely(!d||id>=DE2_RESET_COUNT||id==1))RET(EINVAL);
	return !(mmio_read32((void*)(d->base+0x08))&BIT(id));
}

static const reset_controller_ops de2_reset_ops={
	.assert_reset=de2_reset_assert,.deassert_reset=de2_reset_deassert,
	.status=de2_reset_status,
};

static int de2_clock_probe(device*dev){
	de2_clock_data*d;
	unsigned i,id;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x10))
		RET(ENODEV);
	d->base=dev->res->base;
	spinlock_init(&d->lock);
	d->bus_parent=clk_get(dev,"bus");
	d->mod_parent=clk_get(dev,"mod");
	if(!d->bus_parent||!d->mod_parent)RET(errno?:EPROBE_DEFER);
	for(i=0;i<ARRAYLEN(de2_ids);i++){
		id=de2_ids[i];
		snprintf(d->names[i],sizeof(d->names[i]),"de2-%u",id);
		d->clocks[i]=(de2_clock){.data=d,.id=id};
		d->clocks[i].hw=(clk_hw){
			.name=d->names[i],.ops=&de2_clock_ops,
			.private=&d->clocks[i],
		};
		d->clocks[i].hw.parent_storage=
			(id<=2?d->bus_parent:d->mod_parent)->hw;
		d->clocks[i].hw.parents=&d->clocks[i].hw.parent_storage;
		d->clocks[i].hw.num_parents=1;
		CHKRET(clk_hw_register(&d->clocks[i].hw));
		d->hws[id]=&d->clocks[i].hw;
	}
	d->provider=(clk_provider){
		.dev=dev,.clocks=d->hws,.num_clocks=DE2_CLOCK_COUNT,
		.clock_cells=1,.xlate=clk_provider_simple_xlate,
	};
	CHKRET(clk_provider_register(&d->provider));
	d->resets=(reset_controller){
		.dev=dev,.ops=&de2_reset_ops,.count=DE2_RESET_COUNT,.private=d,
	};
	CHKRET(reset_controller_register(&d->resets));
	dev_info(dev,"Allwinner DE2 clock/reset controller");
	return 0;
}

static of_match de2_clock_of_match[]={
	{"allwinner,sun8i-h3-de2-clk",NULL},
	{NULL,NULL},
};

static driver de2_clock_driver={
	.id="sun8i-de2-ccu",.name="Allwinner DE2 CCU",
	.type=DRIVER_CLOCK,.data_size=sizeof(de2_clock_data),
	.probe=de2_clock_probe,.of=de2_clock_of_match,
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(de2_clock_driver);
