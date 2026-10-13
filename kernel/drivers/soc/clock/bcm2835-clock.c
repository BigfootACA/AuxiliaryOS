/*
 * Minimal Broadcom CPRMAN clock provider.
 *
 * The board device trees expose CPRMAN clock indices to UART, I2C and SPI
 * consumers.  The full firmware-backed PLL tree is outside this kernel's
 * current scope, so expose stable rates for the peripheral clocks while
 * retaining the Linux device-tree clock-provider ABI.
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

#define BCM_CLOCK_COUNT 52

struct bcm_clock_variant{
	unsigned count;
	bool aux;
};

struct bcm_clock_data;

struct bcm_aux_clock{
	clk_hw hw;
	struct bcm_clock_data*data;
	unsigned id;
};

struct bcm_clock_data{
	clk_fixed_rate fixed[BCM_CLOCK_COUNT];
	clk_hw*hws[BCM_CLOCK_COUNT];
	struct bcm_aux_clock aux_clocks[3];
	clk*parent;
	uintn_t base;
	spinlock lock;
	char names[BCM_CLOCK_COUNT][32];
	clk_provider provider;
};

#define BCM2835_AUXENB 0x04

static uint64_t bcm_aux_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate?:250000000;
}

static int bcm_aux_enable(clk_hw*hw){
	struct bcm_aux_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(!c||!c->data)return EINVAL;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+BCM2835_AUXENB));
	mmio_write32((void*)(c->data->base+BCM2835_AUXENB),value|BIT(c->id));
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void bcm_aux_disable(clk_hw*hw){
	struct bcm_aux_clock*c=hw?hw->private:NULL;
	uint32_t value;
	if(!c||!c->data)return;
	spinlock_lock(&c->data->lock);
	value=mmio_read32((void*)(c->data->base+BCM2835_AUXENB));
	mmio_write32((void*)(c->data->base+BCM2835_AUXENB),value&~BIT(c->id));
	spinlock_unlock(&c->data->lock);
}

static int bcm_aux_is_enabled(clk_hw*hw){
	struct bcm_aux_clock*c=hw?hw->private:NULL;
	if(!c||!c->data)return EINVAL;
	return !!(mmio_read32((void*)(c->data->base+BCM2835_AUXENB))&BIT(c->id));
}

static const clk_ops bcm_aux_ops={
	.enable=bcm_aux_enable,
	.disable=bcm_aux_disable,
	.is_enabled=bcm_aux_is_enabled,
	.recalc_rate=bcm_aux_recalc_rate,
};

static const struct bcm_clock_variant bcm_cprman={BCM_CLOCK_COUNT,false};
static const struct bcm_clock_variant bcm_aux={3,true};

static uint64_t bcm_clock_rate(const struct bcm_clock_variant*variant,unsigned id){
	if(variant->aux)return 250000000;
	/* CPRMAN peripheral rates used by the board device trees. */
	switch(id){
		case 17: /* BCM2835_CLOCK_TIMER */ return 1000000;
		case 19: /* BCM2835_CLOCK_UART */ return 48000000;
		case 20: /* BCM2835_CLOCK_VPU */ return 250000000;
		case 21: /* BCM2835_CLOCK_V3D */ return 500000000;
		case 28: /* BCM2835_CLOCK_EMMC */ return 100000000;
		case 30: /* BCM2835_CLOCK_PWM */ return 100000000;
		case 31: /* BCM2835_CLOCK_PCM */ return 250000000;
		case 51: /* BCM2711_CLOCK_EMMC2 */ return 100000000;
		default: return 250000000;
	}
}

static int bcm_clock_probe(device*dev){
	struct bcm_clock_data*d;
	const struct bcm_clock_variant*variant;
	unsigned i;
	if(unlikely(!dev||!dev->data||!dev->of.match||!dev->of.match->data))RET(EINVAL);
	d=dev->data;
	variant=dev->of.match->data;
	spinlock_init(&d->lock);
	if(variant->aux){
		if(!dev->res||dev->res->length<BCM2835_AUXENB+sizeof(uint32_t))
			RET(ERANGE);
		d->base=dev->res->base;
		d->parent=clk_get(dev,NULL);
		if(!d->parent)return errno?:EPROBE_DEFER;
	}
	for(i=0;i<variant->count;i++){
		snprintf(d->names[i],sizeof(d->names[i]),"%s-%u",dev->id,i);
		if(variant->aux){
			d->aux_clocks[i]=(struct bcm_aux_clock){
				.data=d,
				.id=i,
				.hw={
					.name=d->names[i],
					.ops=&bcm_aux_ops,
					.parents=&d->parent->hw,
					.num_parents=1,
					.private=&d->aux_clocks[i],
				},
			};
			d->hws[i]=&d->aux_clocks[i].hw;
		}else{
			d->hws[i]=clk_fixed_rate_init(
				&d->fixed[i],d->names[i],bcm_clock_rate(variant,i)
			);
		}
		if(!d->hws[i])return errno?:ENOMEM;
		if(clk_hw_register(d->hws[i]))return errno?:EIO;
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=variant->count,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if(clk_provider_register(&d->provider))return errno?:EIO;
	dev_info(dev,"Broadcom %s clock provider with %u clocks",variant->aux?"AUX":"CPRMAN",variant->count);
	return 0;
}

static of_match bcm_clock_of_match[]={
	{"brcm,bcm2711-cprman",&bcm_cprman},
	{"brcm,bcm2835-cprman",&bcm_cprman},
	{"brcm,bcm2835-aux",&bcm_aux},
	{NULL,NULL},
};

static driver bcm_clock_driver={
	.id="bcm2835-cprman",
	.name="Broadcom CPRMAN Clock",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(struct bcm_clock_data),
	.probe=bcm_clock_probe,
	.of=bcm_clock_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(bcm_clock_driver);
