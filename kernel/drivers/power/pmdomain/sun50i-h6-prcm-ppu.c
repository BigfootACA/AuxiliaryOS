/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner H6/H616 PRCM power domains, based on Linux
 * drivers/pmdomain/sunxi/sun50i-h6-prcm-ppu.c.
 */

#define TAG "sun50i-prcm-ppu"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_domain.h>
#include<platform.h>

#define SUN50I_PPU_VDD_SYS_REG       0x00U
#define SUN50I_PPU_GPU_REG           0x04U
#define SUN50I_H616_ANA_GATE         BIT(4)
#define SUN50I_H6_CPUS_GATE          BIT(3)
#define SUN50I_H6_AVCC_GATE          BIT(2)
#define SUN50I_GPU_GATE              BIT(0)
#define SUN50I_PPU_MAX_DOMAINS       3U

#define SUN50I_PPU_ALWAYS_ON         BIT(0)
#define SUN50I_PPU_NEGATED           BIT(1)

typedef struct sun50i_ppu_desc{
	const char*name;
	uint32_t offset;
	uint32_t mask;
	unsigned flags;
}sun50i_ppu_desc;

typedef struct sun50i_ppu_variant{
	const sun50i_ppu_desc*domains;
	unsigned count;
}sun50i_ppu_variant;

typedef struct sun50i_ppu sun50i_ppu;
typedef struct sun50i_ppu_domain{
	power_domain domain;
	sun50i_ppu*ppu;
	const sun50i_ppu_desc*desc;
}sun50i_ppu_domain;

struct sun50i_ppu{
	device*dev;
	uint8_t*base;
	size_t length;
	const sun50i_ppu_variant*variant;
	sun50i_ppu_domain domains[SUN50I_PPU_MAX_DOMAINS];
	power_domain*domain_ptrs[SUN50I_PPU_MAX_DOMAINS];
	power_domain_provider provider;
};

static const sun50i_ppu_desc sun50i_h6_domains[]={
	{"AVCC",SUN50I_PPU_VDD_SYS_REG,SUN50I_H6_AVCC_GATE,0},
	{"CPUS",SUN50I_PPU_VDD_SYS_REG,SUN50I_H6_CPUS_GATE,0},
	{"GPU",SUN50I_PPU_GPU_REG,SUN50I_GPU_GATE,0},
};

static const sun50i_ppu_desc sun50i_h616_domains[]={
	{"PLL",SUN50I_PPU_VDD_SYS_REG,SUN50I_H6_AVCC_GATE,SUN50I_PPU_ALWAYS_ON|SUN50I_PPU_NEGATED},
	{"ANA",SUN50I_PPU_VDD_SYS_REG,SUN50I_H616_ANA_GATE,SUN50I_PPU_ALWAYS_ON},
	{"GPU",SUN50I_PPU_GPU_REG,SUN50I_GPU_GATE,SUN50I_PPU_NEGATED},
};

static const sun50i_ppu_variant sun50i_h6_variant={
	.domains=sun50i_h6_domains,
	.count=ARRAY_SIZE(sun50i_h6_domains),
};

static const sun50i_ppu_variant sun50i_h616_variant={
	.domains=sun50i_h616_domains,
	.count=ARRAY_SIZE(sun50i_h616_domains),
};

static bool sun50i_ppu_is_on(sun50i_ppu_domain*pd){
	bool bit=!!(mmio_read32(pd->ppu->base+pd->desc->offset)&pd->desc->mask);
	return bit^!!(pd->desc->flags&SUN50I_PPU_NEGATED);
}

static int sun50i_ppu_set(sun50i_ppu_domain*pd,bool on){
	uint32_t value;
	bool set;
	if(unlikely(!pd||!pd->ppu||!pd->desc))return EINVAL;
	set=on^!!(pd->desc->flags&SUN50I_PPU_NEGATED);
	value=mmio_read32(pd->ppu->base+pd->desc->offset);
	if(set)value|=pd->desc->mask;
	else value&=~pd->desc->mask;
	mmio_write32(pd->ppu->base+pd->desc->offset,value);
	mem_barrier();
	return sun50i_ppu_is_on(pd)==on?0:EIO;
}

static int sun50i_ppu_power_on(power_domain*domain){
	sun50i_ppu_domain*pd=domain?domain->private:NULL;
	if(pd)return sun50i_ppu_set(pd,true);
	return EINVAL;
}

static int sun50i_ppu_power_off(power_domain*domain){
	sun50i_ppu_domain*pd=domain?domain->private:NULL;
	if(unlikely(!pd))return EINVAL;
	if(pd->desc->flags&SUN50I_PPU_ALWAYS_ON)return EPERM;
	return sun50i_ppu_set(pd,false);
}

static const power_domain_ops sun50i_ppu_ops={
	.power_on=sun50i_ppu_power_on,
	.power_off=sun50i_ppu_power_off,
};

static int sun50i_ppu_probe(device*dev){
	sun50i_ppu*ppu;
	device_mem*mem;
	unsigned i;
	int r;
	if(unlikely(!dev||!(ppu=dev->data)||!dev->of.match||!(mem=dev->res)))return EINVAL;
	memzero(ppu,sizeof(*ppu));
	ppu->variant=dev->of.match->data;
	if(!ppu->variant||!ppu->variant->count||ppu->variant->count>SUN50I_PPU_MAX_DOMAINS)return EINVAL;
	if(mem->length<SUN50I_PPU_GPU_REG+sizeof(uint32_t))return EINVAL;
	ppu->dev=dev;
	ppu->base=(uint8_t*)(uintptr_t)mem->base;
	ppu->length=mem->length;
	for(i=0;i<ppu->variant->count;i++){
		sun50i_ppu_domain*pd=&ppu->domains[i];
		pd->ppu=ppu;
		pd->desc=&ppu->variant->domains[i];
		pd->domain=(power_domain){
			.name=pd->desc->name,
			.id=i,
			.ops=&sun50i_ppu_ops,
			.private=pd,
			.powered=sun50i_ppu_is_on(pd),
		};
		ppu->domain_ptrs[i]=&pd->domain;
	}
	ppu->provider=(power_domain_provider){
		.dev=dev,
		.domains=ppu->domain_ptrs,
		.num_domains=ppu->variant->count,
		.power_domain_cells=1,
		.private=ppu,
	};
	if((r=power_domain_provider_register(&ppu->provider))!=0)return r;
	dev_info(dev,"registered %u PRCM power domains",ppu->variant->count);
	return 0;
}

static int sun50i_ppu_remove(device*dev){
	sun50i_ppu*ppu;
	int r;
	if(unlikely(!dev||!(ppu=dev->data)))return EINVAL;
	if(ppu->provider.registered&&(r=power_domain_provider_unregister(&ppu->provider))!=0)return r;
	ppu->base=NULL;
	ppu->length=0;
	ppu->variant=NULL;
	return 0;
}

static of_match sun50i_ppu_of_match[]={
	{"allwinner,sun50i-h6-prcm-ppu",&sun50i_h6_variant},
	{"allwinner,sun50i-h616-prcm-ppu",&sun50i_h616_variant},
	{NULL,NULL},
};

static driver sun50i_ppu_driver={
	.id="sun50i-h6-prcm-ppu",
	.name="Allwinner H6/H616 PRCM PPU",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun50i_ppu),
	.of=sun50i_ppu_of_match,
	.features={.mmio=true},
	.probe=sun50i_ppu_probe,
	.remove=sun50i_ppu_remove,
};

REGISTER_DRIVER(sun50i_ppu_driver);
