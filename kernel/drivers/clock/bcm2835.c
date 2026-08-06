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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>

#define BCM_CLOCK_COUNT 52

struct bcm_clock_variant{
	unsigned count;
	bool aux;
};

struct bcm_clock_data{
	clk_fixed_rate fixed[BCM_CLOCK_COUNT];
	clk_hw*hws[BCM_CLOCK_COUNT];
	char names[BCM_CLOCK_COUNT][32];
	clk_provider provider;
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
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match||
	   !(variant=dev->of.match->data)))RET(EINVAL);
	for(i=0;i<variant->count;i++){
		snprintf(d->names[i],sizeof(d->names[i]),"%s-%u",dev->id,i);
		d->hws[i]=clk_fixed_rate_init(
			&d->fixed[i],d->names[i],bcm_clock_rate(variant,i)
		);
		if(!d->hws[i])return errno?:ENOMEM;
		if(clk_hw_register(d->hws[i]))return errno?:EIO;
	}
	d->provider=(clk_provider){
		.dev=dev,.clocks=d->hws,.num_clocks=variant->count,
		.clock_cells=1,.xlate=clk_provider_simple_xlate,
	};
	if(clk_provider_register(&d->provider))return errno?:EIO;
	dev_info(dev,"Broadcom %s clock provider with %u clocks",
		variant->aux?"AUX":"CPRMAN",variant->count);
	return 0;
}

static driver bcm_clock_driver={
	.id="bcm2835-cprman",
	.name="Broadcom CPRMAN Clock",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(struct bcm_clock_data),
	.probe=bcm_clock_probe,
	.of=(of_match[]){
		{"brcm,bcm2711-cprman",&bcm_cprman},
		{"brcm,bcm2835-cprman",&bcm_cprman},
		{"brcm,bcm2835-aux",&bcm_aux},
		{NULL,NULL},
	},
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(bcm_clock_driver);
