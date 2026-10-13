/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner Crypto Engine registration, based on Linux sun8i-ce.
 */

#define TAG "sun8i-ce"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"sun8i-ce.h"

static int ce_cleanup(sun8i_ce*ce){
	int r;
	if(!ce)return 0;
	if(ce->provider_registered){
		if((r=crypto_provider_unregister(&ce->provider))!=0)return r;
		ce->provider_registered=false;
	}
	if(ce->hwrng_registered){
		if((r=hwrng_unregister(&ce->hwrng))!=0)return r;
		ce->hwrng_registered=false;
	}
	if(ce->irq_registered){
		irq_disable(ce->irq);
		if((r=irq_unregister_handler(ce->irq,sun8i_ce_irq,ce))!=0)return r;
		ce->irq_registered=false;
	}
	if(ce->reset_deasserted){
		reset_control_assert(ce->reset);
		ce->reset_deasserted=false;
	}
	while(ce->enabled_clocks){
		ce->enabled_clocks--;
		clk_disable_unprepare(ce->clocks[ce->enabled_clocks]);
	}
	for(unsigned i=0;i<ce->variant->clock_count;i++){
		clk_put(ce->clocks[i]);
		ce->clocks[i]=NULL;
	}
	reset_control_put(ce->reset);
	ce->reset=NULL;
	return 0;
}

static int ce_probe(device*dev){
	sun8i_ce*ce;
	irq_type irq_type;
	uint32_t die;
	int r;
	if(unlikely(!dev||!(ce=dev->data)||!dev->of.match||!(ce->variant=dev->of.match->data)||!dev->res||dev->res->length<0x30))RET(ENODEV);
	ce->dev=dev;
	ce->base=(uint8_t*)(uintptr_t)dev->res->base;
	mutex_init(&ce->hardware_lock,"sun8i-ce-hardware");
	for(unsigned i=0;i<CE_MAX_FLOWS;i++)completion_init(&ce->completions[i],"sun8i-ce-flow");
	for(unsigned i=0;i<ce->variant->clock_count;i++){
		if(!(ce->clocks[i]=clk_get(dev,ce->variant->clock_names[i]))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if(ce->variant->clock_rates[i]){
			r=clk_set_rate(ce->clocks[i],ce->variant->clock_rates[i]);
			if(r&&r!=ENOTSUP&&r!=ERANGE)goto fail;
			if(r)dev_warn(dev,"cannot set %s clock to %u Hz: %s",ce->variant->clock_names[i],ce->variant->clock_rates[i],strerror(r));
		}
		if((r=clk_prepare_enable(ce->clocks[i]))!=0)goto fail;
		ce->enabled_clocks++;
	}
	if(!(ce->reset=reset_control_get(dev,NULL))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=reset_control_deassert(ce->reset))!=0)goto fail;
	ce->reset_deasserted=true;
	if((r=of_irq_get(&dev->of,0,&ce->irq,&irq_type))!=0)goto fail;
	if((r=irq_register(ce->irq,sun8i_ce_irq,ce,"sun8i-ce-ns"))!=0)goto fail;
	ce->irq_registered=true;
	if(irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(ce->irq,irq_type))!=0)goto fail;
	irq_enable(ce->irq);
	ce->provider=(crypto_provider){
		.name=dev->id,
		.dev=dev,
		.ops=&sun8i_ce_crypto_ops,
		.priority=200,
		.private=ce,
	};
	if((r=crypto_provider_register(&ce->provider))!=0)goto fail;
	ce->provider_registered=true;
	if(ce->variant->trng_algorithm!=CE_ALG_NONE){
		ce->hwrng=(hwrng_device){
			.name="sun8i-ce-trng",
			.dev=dev,
			.ops=&sun8i_ce_hwrng_ops,
			.private=ce,
			.quality=900,
		};
		if((r=hwrng_register(&ce->hwrng))!=0)goto fail;
		ce->hwrng_registered=true;
	}
	die=(mmio_read32(ce->base+CE_CTR)>>16)&7U;
	dev_info(dev,"%s Crypto Engine die %u%s",ce->variant->name,die,ce->hwrng_registered?" with TRNG":"");
	return 0;
fail:
	(void)ce_cleanup(ce);
	return r;
}

static int ce_remove(device*dev){
	return ce_cleanup(dev?dev->data:NULL);
}

#define CE_CLOCKS_2 {"bus","mod"}
#define CE_CLOCKS_3 {"bus","mod","ram"}
#define CE_CLOCKS_4 {"bus","mod","ram","trng"}
#define CE_RATES_50 {0,50000000U}
#define CE_RATES_300 {0,300000000U}

static const ce_variant ce_h3={
	.name="H3",
	.clock_names=CE_CLOCKS_2,
	.clock_rates=CE_RATES_50,
	.clock_count=2,
	.hash_mask=CE_HASH_ALL,
	.esr_type=CE_ESR_H3,
	.trng_algorithm=CE_ALG_NONE,
};

static const ce_variant ce_r40={
	.name="R40",
	.clock_names=CE_CLOCKS_2,
	.clock_rates=CE_RATES_300,
	.clock_count=2,
	.hash_mask=CE_HASH_BASE,
	.esr_type=CE_ESR_NIBBLE,
	.trng_algorithm=CE_ALG_NONE,
};

static const ce_variant ce_d1={
	.name="D1",
	.clock_names=CE_CLOCKS_4,
	.clock_rates=CE_RATES_300,
	.clock_count=4,
	.hash_mask=CE_HASH_ALL,
	.esr_type=CE_ESR_NIBBLE,
	.trng_algorithm=CE_ALG_TRNG,
};

static const ce_variant ce_a64={
	.name="A64",
	.clock_names=CE_CLOCKS_2,
	.clock_rates=CE_RATES_300,
	.clock_count=2,
	.hash_mask=CE_HASH_BASE,
	.esr_type=CE_ESR_NIBBLE,
	.trng_algorithm=CE_ALG_NONE,
};

static const ce_variant ce_h5={
	.name="H5",
	.clock_names=CE_CLOCKS_2,
	.clock_rates=CE_RATES_300,
	.clock_count=2,
	.hash_mask=CE_HASH_BASE,
	.esr_type=CE_ESR_NIBBLE,
	.trng_algorithm=CE_ALG_NONE,
};

static const ce_variant ce_h6={
	.name="H6",
	.clock_names=CE_CLOCKS_3,
	.clock_rates=CE_RATES_300,
	.clock_count=3,
	.hash_mask=CE_HASH_ALL,
	.esr_type=CE_ESR_H6,
	.trng_algorithm=CE_ALG_TRNG_V2,
	.cipher_length_bytes=true,
	.hash_length_bits=true,
	.trng_length_bytes=true,
};

static const ce_variant ce_h616={
	.name="H616",
	.clock_names=CE_CLOCKS_4,
	.clock_rates=CE_RATES_300,
	.clock_count=4,
	.hash_mask=CE_HASH_ALL,
	.esr_type=CE_ESR_H6,
	.trng_algorithm=CE_ALG_TRNG_V2,
	.cipher_length_bytes=true,
	.hash_length_bits=true,
	.trng_length_bytes=true,
	.word_addresses=true,
};

#undef CE_CLOCKS_2
#undef CE_CLOCKS_3
#undef CE_CLOCKS_4
#undef CE_RATES_50
#undef CE_RATES_300

static const of_match ce_matches[]={
	{"allwinner,sun8i-h3-crypto",&ce_h3},
	{"allwinner,sun8i-r40-crypto",&ce_r40},
	{"allwinner,sun20i-d1-crypto",&ce_d1},
	{"allwinner,sun50i-a64-crypto",&ce_a64},
	{"allwinner,sun50i-h5-crypto",&ce_h5},
	{"allwinner,sun50i-h6-crypto",&ce_h6},
	{"allwinner,sun50i-h616-crypto",&ce_h616},
	{NULL,NULL},
};

static driver ce_driver={
	.id="sun8i-ce",
	.name="Allwinner Crypto Engine",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun8i_ce),
	.probe=ce_probe,
	.remove=ce_remove,
	.of=(of_match*)ce_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ce_driver);
