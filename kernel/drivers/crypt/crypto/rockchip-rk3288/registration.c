/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip RK3288/RK3328/RK3399 crypto accelerator registration. */

#define TAG "rockchip-crypto"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>
#include<platform.h>
#include "rockchip-crypto.h"

#define RK_CRYPTO_INTSTS 0x0000U
#define RK_CRYPTO_INTENA 0x0004U
#define RK_CRYPTO_ALL_INTERRUPTS 0x3fU
#define RK_CRYPTO_MINIMUM_SIZE 0x224U

static inline void rk_write(rk_crypto*rk,unsigned offset,uint32_t value){
	mmio_write32(rk->base+offset,value);
}

static int rk_get_resources(rk_crypto*rk){
	fdt tree=of_node_get_fdt(&rk->dev->of);
	int count,index,r;
	count=of_count_phandle_with_args(&rk->dev->of,"clocks","#clock-cells");
	if(count<(int)rk->variant->clocks||count>(int)RK_CRYPTO_MAX_CLOCKS)return EINVAL;
	for(int i=0;i<count;i++){
		rk->clocks[i]=clk_get_index(rk->dev,(unsigned)i);
		if(!rk->clocks[i])return errno?:EPROBE_DEFER;
		rk->clock_count++;
	}
	if(rk->variant->limit_sclk&&tree){
		index=fdt_stringlist_search(tree,rk->dev->of.node,"clock-names","sclk");
		if(index>=0&&index<count&&clk_get_rate(rk->clocks[index])>150000000U&&(r=clk_set_rate(rk->clocks[index],150000000U))!=0)return r;
	}
	count=of_count_phandle_with_args(&rk->dev->of,"resets","#reset-cells");
	if(count<=0||count>(int)RK_CRYPTO_MAX_RESETS)return EINVAL;
	for(int i=0;i<count;i++){
		rk->resets[i]=reset_control_get_index(rk->dev,(unsigned)i);
		if(!rk->resets[i])return errno?:EPROBE_DEFER;
		rk->reset_count++;
	}
	return 0;
}

static int rk_enable_hardware(rk_crypto*rk){
	unsigned i;
	int r;
	for(i=0;i<rk->reset_count;i++)if((r=reset_control_assert(rk->resets[i]))!=0)return r;
	usleep(10);
	for(i=0;i<rk->reset_count;i++)if((r=reset_control_deassert(rk->resets[i]))!=0)return r;
	for(i=0;i<rk->clock_count;i++)if((r=clk_prepare_enable(rk->clocks[i]))!=0){
		while(i)clk_disable_unprepare(rk->clocks[--i]);
		return r;
	}
	rk->clocks_on=true;
	return 0;
}

static void rk_release(rk_crypto*rk){
	if(!rk)return;
	if(rk->clocks_on)for(unsigned i=rk->clock_count;i;i--)clk_disable_unprepare(rk->clocks[i-1U]);
	rk->clocks_on=false;
	for(unsigned i=0;i<rk->clock_count;i++){
		clk_put(rk->clocks[i]);
		rk->clocks[i]=NULL;
	}
	rk->clock_count=0;
	for(unsigned i=0;i<rk->reset_count;i++){
		reset_control_put(rk->resets[i]);
		rk->resets[i]=NULL;
	}
	rk->reset_count=0;
	free(rk->rng_name);
	rk->rng_name=NULL;
}

static const rk_crypto_variant rk3288_variant={4,false,true};
static const rk_crypto_variant rk3328_variant={3,false,false};
static const rk_crypto_variant rk3399_variant={3,true,false};

static of_match rk_crypto_matches[]={
	{"rockchip,rk3288-crypto",&rk3288_variant},
	{"rockchip,rk3328-crypto",&rk3328_variant},
	{"rockchip,rk3399-crypto",&rk3399_variant},
	{NULL,NULL},
};

static int rk_crypto_probe(device*dev){
	rk_crypto*rk;
	int r;
	if(unlikely(!dev||!(rk=dev->data)||!dev->res||dev->res->length<RK_CRYPTO_MINIMUM_SIZE||!dev->of.match||!(rk->variant=dev->of.match->data)))return ENODEV;
	rk->dev=dev;
	rk->base=(uint8_t*)(uintptr_t)dev->res->base;
	mutex_init(&rk->hardware_lock,"rockchip-crypto");
	if((r=rk_get_resources(rk))!=0)goto fail;
	if((r=rk_enable_hardware(rk))!=0)goto fail;
	rk_write(rk,RK_CRYPTO_INTENA,0);
	rk_write(rk,RK_CRYPTO_INTSTS,RK_CRYPTO_ALL_INTERRUPTS);
	rk->provider=(crypto_provider){
		.name=dev->id,
		.dev=dev,
		.ops=&rk_crypto_ops,
		.priority=300,
		.private=rk,
	};
	if((r=crypto_provider_register(&rk->provider))!=0)goto fail;
	rk->provider_registered=true;
	if(rk->variant->trng){
		rk->rng_name=of_get_path(&dev->of,NULL);
		if(!rk->rng_name){
			r=errno?:ENOMEM;
			goto fail_provider;
		}
		rk->rng=(hwrng_device){
			.name=rk->rng_name,
			.dev=dev,
			.ops=&rk_rng_ops,
			.private=rk,
			.quality=300,
		};
		if((r=hwrng_register(&rk->rng))!=0)goto fail_provider;
		rk->rng_registered=true;
	}
	dev_info(dev,"Rockchip crypto accelerator (%u clocks%s)",rk->clock_count,rk->variant->trng?", TRNG":"");
	return 0;
fail_provider:
	crypto_provider_unregister(&rk->provider);
	rk->provider_registered=false;
fail:
	rk_release(rk);
	return r;
}

static int rk_crypto_remove(device*dev){
	rk_crypto*rk=dev?dev->data:NULL;
	int r;
	if(!rk)return EINVAL;
	if(rk->provider_registered){
		if((r=crypto_provider_unregister(&rk->provider))!=0)return r;
		rk->provider_registered=false;
	}
	if(rk->rng_registered){
		if((r=hwrng_unregister(&rk->rng))!=0)return r;
		rk->rng_registered=false;
	}
	rk_crypto_clear_cipher_state(rk);
	rk_release(rk);
	return 0;
}

static driver rk_crypto_driver={
	.id="rockchip-rk3288-crypto",
	.name="Rockchip RK3288 crypto accelerator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_crypto),
	.probe=rk_crypto_probe,
	.remove=rk_crypto_remove,
	.of=rk_crypto_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(rk_crypto_driver);
