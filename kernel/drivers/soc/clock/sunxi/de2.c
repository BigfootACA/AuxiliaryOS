/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner DE2/DE3/DE33 clock/reset controller, based on Linux
 * ccu-sun8i-de2.c.
 */

#define TAG "sunxi-de-ccu"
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

#define DE_CLOCK_COUNT 11U
#define DE_RESET_COUNT 4U

#define DE_CLK_BUS_MIXER0 0U
#define DE_CLK_BUS_MIXER1 1U
#define DE_CLK_BUS_WB     2U
#define DE_CLK_MIXER0     6U
#define DE_CLK_MIXER1     7U
#define DE_CLK_WB         8U
#define DE_CLK_BUS_ROT    9U
#define DE_CLK_ROT        10U

typedef struct de_clock_data de_clock_data;

typedef struct de_variant{
	uint16_t clock_mask;
	uint8_t reset_mask;
	bool de33;
	const char*name;
}de_variant;

typedef struct de_clock{
	clk_hw hw;
	de_clock_data*data;
	unsigned id;
}de_clock;

struct de_clock_data{
	device*dev;
	const de_variant*variant;
	uintn_t base;
	spinlock lock;
	clk*bus_parent;
	clk*mod_parent;
	reset_control*reset;
	de_clock clocks[8];
	clk_hw*hws[DE_CLOCK_COUNT];
	char names[8][24];
	unsigned registered;
	clk_provider provider;
	reset_controller resets;
	bool provider_registered;
	bool resets_registered;
	bool bus_enabled;
	bool mod_enabled;
	bool reset_deasserted;
};

static const uint8_t de_ids[]={
	DE_CLK_BUS_MIXER0,DE_CLK_BUS_MIXER1,DE_CLK_BUS_WB,
	DE_CLK_MIXER0,DE_CLK_MIXER1,DE_CLK_WB,
	DE_CLK_BUS_ROT,DE_CLK_ROT,
};

static bool de_clock_location(unsigned id,unsigned*offset,unsigned*bit){
	if(id<=DE_CLK_BUS_WB)*offset=0x04,*bit=id;
	else if(id>=DE_CLK_MIXER0&&id<=DE_CLK_WB)
		*offset=0x00,*bit=id-DE_CLK_MIXER0;
	else if(id==DE_CLK_BUS_ROT)*offset=0x04,*bit=3;
	else if(id==DE_CLK_ROT)*offset=0x00,*bit=3;
	else return false;
	return true;
}

static bool de_clock_divider(unsigned id,unsigned*shift){
	if(id>=DE_CLK_MIXER0&&id<=DE_CLK_WB)*shift=(id-DE_CLK_MIXER0)*4U;
	else if(id==DE_CLK_ROT)*shift=12;
	else return false;
	return true;
}

static int de_clock_enable(clk_hw*hw){
	de_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(unlikely(!c||!c->data||!de_clock_location(c->id,&offset,&bit)))
		RET(EINVAL);
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+offset));
	mmio_write32((void*)(c->data->base+offset),value|BIT(bit));
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void de_clock_disable(clk_hw*hw){
	de_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	uint32_t value;
	if(unlikely(!c||!c->data||!de_clock_location(c->id,&offset,&bit)))return;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+offset));
	mmio_write32((void*)(c->data->base+offset),value&~BIT(bit));
	spinlock_unlock(&c->data->lock);
}

static int de_clock_is_enabled(clk_hw*hw){
	de_clock*c=hw?hw->private:NULL;
	unsigned offset,bit;
	if(unlikely(!c||!c->data||!de_clock_location(c->id,&offset,&bit)))
		RET(EINVAL);
	return !!(mmio_read32((void*)(c->data->base+offset))&BIT(bit));
}

static uint64_t de_clock_rate(clk_hw*hw,uint64_t parent_rate){
	de_clock*c=hw?hw->private:NULL;
	unsigned shift;
	if(!c||!c->data)return 0;
	if(!de_clock_divider(c->id,&shift))return parent_rate;
	return parent_rate/(((mmio_read32((void*)(c->data->base+0x0c))>>shift)&
		0xfU)+1U);
}

static uint64_t de_clock_best_rate(
	uint64_t wanted,uint64_t parent,
	unsigned*divider
){
	uint64_t best=0;
	unsigned best_div=1;
	for(unsigned div=1;div<=16;div++){
		uint64_t rate=parent/div;
		bool better=!best||(rate<=wanted&&(best>wanted||rate>best))||(rate>wanted&&best>wanted&&rate<best);
		if(better)best=rate,best_div=div;
	}
	if(divider)*divider=best_div;
	return best;
}

static int64_t de_clock_round_rate(
	clk_hw*hw,uint64_t rate,
	uint64_t*parent_rate
){
	de_clock*c=hw?hw->private:NULL;
	unsigned shift;
	if(unlikely(!c||!c->data||!parent_rate||!rate))return -EINVAL;
	if(!de_clock_divider(c->id,&shift))return (int64_t)*parent_rate;
	return (int64_t)de_clock_best_rate(rate,*parent_rate,NULL);
}

static int de_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	de_clock*c=hw?hw->private:NULL;
	unsigned shift,divider;
	uint32_t value;
	if(unlikely(!c||!c->data||!rate||!de_clock_divider(c->id,&shift)))RET(EINVAL);
	if(de_clock_best_rate(rate,parent_rate,&divider)!=rate)RET(ERANGE);
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+0x0c));
	value=(value&~(UINT32_C(0xf)<<shift))|((divider-1U)<<shift);
	mmio_write32((void*)(c->data->base+0x0c),value);
	spinlock_unlock(&c->data->lock);
	return 0;
}

static const clk_ops de_clock_ops={
	.enable=de_clock_enable,
	.disable=de_clock_disable,
	.is_enabled=de_clock_is_enabled,
	.recalc_rate=de_clock_rate,
	.round_rate=de_clock_round_rate,
	.set_rate=de_clock_set_rate,
};

static int de_reset_update(
	reset_controller*controller,uint32_t id,
	bool asserted
){
	de_clock_data*d=controller?controller->private:NULL;
	uint32_t value;
	if(unlikely(!d||id>=DE_RESET_COUNT||!(d->variant->reset_mask&BIT(id))))
		RET(EINVAL);
	spinlock_lock(&d->lock);
	value=mmio_read32((void*)(d->base+0x08));
	if(asserted)value&=~BIT(id);else value|=BIT(id);
	mmio_write32((void*)(d->base+0x08),value);
	spinlock_unlock(&d->lock);
	return 0;
}

static int de_reset_assert(reset_controller*c,uint32_t id){
	return de_reset_update(c,id,true);
}

static int de_reset_deassert(reset_controller*c,uint32_t id){
	return de_reset_update(c,id,false);
}

static int de_reset_status(reset_controller*controller,uint32_t id){
	de_clock_data*d=controller?controller->private:NULL;
	if(unlikely(!d||id>=DE_RESET_COUNT||!(d->variant->reset_mask&BIT(id))))
		RET(EINVAL);
	return !(mmio_read32((void*)(d->base+0x08))&BIT(id));
}

static const reset_controller_ops de_reset_ops={
	.assert_reset=de_reset_assert,
	.deassert_reset=de_reset_deassert,
	.status=de_reset_status,
};

static int de_clock_cleanup(de_clock_data*d){
	int r;
	if(!d)return 0;
	if(d->resets_registered){
		if((r=reset_controller_unregister(&d->resets))!=0)return r;
		d->resets_registered=false;
	}
	if(d->provider_registered){
		if((r=clk_provider_unregister(&d->provider))!=0)return r;
		d->provider_registered=false;
	}
	while(d->registered){
		if((r=clk_hw_unregister(&d->clocks[d->registered-1U].hw))!=0)
			return r;
		d->registered--;
	}
	if(d->reset_deasserted){
		reset_control_assert(d->reset),d->reset_deasserted=false;
	}
	if(d->mod_enabled){
		clk_disable_unprepare(d->mod_parent),d->mod_enabled=false;
	}
	if(d->bus_enabled){
		clk_disable_unprepare(d->bus_parent),d->bus_enabled=false;
	}
	reset_control_put(d->reset),d->reset=NULL;
	clk_put(d->mod_parent),d->mod_parent=NULL;
	clk_put(d->bus_parent),d->bus_parent=NULL;
	return 0;
}

static int de_clock_probe(device*dev){
	de_clock_data*d;
	unsigned id;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match||!(d->variant=dev->of.match->data)||!dev->res||dev->res->length<0x10))
		RET(ENODEV);
	d->dev=dev,d->base=dev->res->base;
	spinlock_init(&d->lock);
	d->bus_parent=clk_get(dev,"bus");
	d->mod_parent=clk_get(dev,"mod");
	d->reset=reset_control_get(dev,NULL);
	if(!d->bus_parent||!d->mod_parent||!d->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->bus_parent))!=0)goto fail;
	d->bus_enabled=true;
	if((r=clk_prepare_enable(d->mod_parent))!=0)goto fail;
	d->mod_enabled=true;
	if((r=reset_control_deassert(d->reset))!=0)goto fail;
	d->reset_deasserted=true;
	if(d->variant->de33){
		mmio_write32((void*)(d->base+0x24),0);
		mmio_write32((void*)(d->base+0x28),0x0000a980U);
	}
	for(size_t i=0;i<ARRAY_SIZE(de_ids);i++){
		id=de_ids[i];
		if(!(d->variant->clock_mask&BIT(id)))continue;
		snprintf(d->names[d->registered],sizeof(d->names[0]),"de-%u",id);
		d->clocks[d->registered]=(de_clock){.data=d,.id=id};
		d->clocks[d->registered].hw=(clk_hw){
			.name=d->names[d->registered],
			.ops=&de_clock_ops,
			.private=&d->clocks[d->registered],
		};
		d->clocks[d->registered].hw.parent_storage=
			(id<=DE_CLK_BUS_WB||id==DE_CLK_BUS_ROT?
			d->bus_parent:d->mod_parent)->hw;
		d->clocks[d->registered].hw.parents=
			&d->clocks[d->registered].hw.parent_storage;
		d->clocks[d->registered].hw.num_parents=1;
		if((r=clk_hw_register(&d->clocks[d->registered].hw))!=0)goto fail;
		d->hws[id]=&d->clocks[d->registered].hw;
		d->registered++;
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=DE_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&d->provider))!=0)goto fail;
	d->provider_registered=true;
	d->resets=(reset_controller){
		.dev=dev,
		.ops=&de_reset_ops,
		.count=DE_RESET_COUNT,
		.private=d,
	};
	if((r=reset_controller_register(&d->resets))!=0)goto fail;
	d->resets_registered=true;
	dev_info(dev,"%s clock/reset controller",d->variant->name);
	return 0;
fail:
	(void)de_clock_cleanup(d);
	return r;
}

static int de_clock_remove(device*dev){
	return de_clock_cleanup(dev?dev->data:NULL);
}

#define DE_MASK_BASIC (BIT(DE_CLK_BUS_MIXER0)|BIT(DE_CLK_BUS_MIXER1)|\
	BIT(DE_CLK_BUS_WB)|BIT(DE_CLK_MIXER0)|BIT(DE_CLK_MIXER1)|BIT(DE_CLK_WB))
#define DE_MASK_ROT (DE_MASK_BASIC|BIT(DE_CLK_BUS_ROT)|BIT(DE_CLK_ROT))

static const de_variant de_a83t={
	.clock_mask=DE_MASK_ROT,
	.reset_mask=BIT(0)|BIT(2)|BIT(3),
	.name="A83T DE2",
};
static const de_variant de_h3={
	.clock_mask=DE_MASK_BASIC,
	.reset_mask=BIT(0)|BIT(2),
	.name="H3 DE2",
};
static const de_variant de_r40={
	.clock_mask=DE_MASK_ROT,
	.reset_mask=BIT(0)|BIT(2)|BIT(3),
	.name="R40 DE2",
};
static const de_variant de_v3s={
	.clock_mask=BIT(DE_CLK_BUS_MIXER0)|BIT(DE_CLK_BUS_WB)|
		BIT(DE_CLK_MIXER0)|BIT(DE_CLK_WB),
	.reset_mask=BIT(0)|BIT(2)|BIT(3),
	.name="V3s DE2",
};
static const de_variant de_a64={
	.clock_mask=DE_MASK_ROT,
	.reset_mask=BIT(0)|BIT(1)|BIT(2)|BIT(3),
	.name="A64 DE2",
};
static const de_variant de_h5={
	.clock_mask=DE_MASK_BASIC,
	.reset_mask=BIT(0)|BIT(1)|BIT(2),
	.name="H5 DE2",
};
static const de_variant de_h6={
	.clock_mask=DE_MASK_BASIC,
	.reset_mask=BIT(0)|BIT(1)|BIT(2),
	.name="H6 DE3",
};
static const de_variant de_h616={
	.clock_mask=DE_MASK_BASIC,
	.reset_mask=BIT(0)|BIT(1)|BIT(2),
	.de33=true,
	.name="H616 DE33",
};

static const of_match de_clock_of_match[]={
	{"allwinner,sun8i-a83t-de2-clk",&de_a83t},
	{"allwinner,sun8i-h3-de2-clk",&de_h3},
	{"allwinner,sun8i-r40-de2-clk",&de_r40},
	{"allwinner,sun8i-v3s-de2-clk",&de_v3s},
	{"allwinner,sun50i-a64-de2-clk",&de_a64},
	{"allwinner,sun50i-h5-de2-clk",&de_h5},
	{"allwinner,sun50i-h6-de3-clk",&de_h6},
	{"allwinner,sun50i-h616-de33-clk",&de_h616},
	{NULL,NULL},
};

static driver de_clock_driver={
	.id="sunxi-de-ccu",
	.name="Allwinner display engine CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(de_clock_data),
	.probe=de_clock_probe,
	.remove=de_clock_remove,
	.of=(of_match*)de_clock_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(de_clock_driver);
