/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * BCM2835/BCM2836 ARMCTRL interrupt controller, adapted from Linux irq-bcm2835.c.
 */

#define TAG "bcm2836-armctrl-intc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>

#define BCM_ARMCTRL_BANKS              3U
#define BCM_ARMCTRL_IRQS_PER_BANK      32U
#define BCM_ARMCTRL_IRQ_COUNT          (BCM_ARMCTRL_BANKS*BCM_ARMCTRL_IRQS_PER_BANK)
#define BCM_ARMCTRL_BANK0_IRQS         8U
#define BCM_ARMCTRL_PENDING0           0x00U
#define BCM_ARMCTRL_PENDING1           0x04U
#define BCM_ARMCTRL_PENDING2           0x08U
#define BCM_ARMCTRL_FIQ_CONTROL        0x0cU
#define BCM_ARMCTRL_ENABLE1            0x10U
#define BCM_ARMCTRL_ENABLE2            0x14U
#define BCM_ARMCTRL_ENABLE0            0x18U
#define BCM_ARMCTRL_DISABLE1           0x1cU
#define BCM_ARMCTRL_DISABLE2           0x20U
#define BCM_ARMCTRL_DISABLE0           0x24U
#define BCM_ARMCTRL_BANK0_MASK         0x000000ffU
#define BCM_ARMCTRL_BANK1_PENDING      BIT(8)
#define BCM_ARMCTRL_BANK2_PENDING      BIT(9)
#define BCM_ARMCTRL_SHORTCUT1_MASK     0x00007c00U
#define BCM_ARMCTRL_SHORTCUT2_MASK     0x001f8000U
#define BCM_ARMCTRL_SHORTCUT_SHIFT     10U

typedef struct bcm_armctrl_intc{
	device*dev;
	uint8_t*base;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
	unsigned parent_irq;
}bcm_armctrl_intc;

static const uint8_t bcm_armctrl_enable_offsets[]={
	BCM_ARMCTRL_ENABLE0,
	BCM_ARMCTRL_ENABLE1,
	BCM_ARMCTRL_ENABLE2,
};
static const uint8_t bcm_armctrl_disable_offsets[]={
	BCM_ARMCTRL_DISABLE0,
	BCM_ARMCTRL_DISABLE1,
	BCM_ARMCTRL_DISABLE2,
};
static const uint8_t bcm_armctrl_shortcuts[]={
	7,9,10,18,19,21,22,23,24,25,30,
};

static inline uint32_t bcm_armctrl_read(bcm_armctrl_intc*intc,unsigned offset){
	return mmio_read32(intc->base+offset);
}

static inline void bcm_armctrl_write(bcm_armctrl_intc*intc,unsigned offset,uint32_t value){
	mmio_write32(intc->base+offset,value);
}

static void bcm_armctrl_set_enabled(irq_data*data,bool enable){
	bcm_armctrl_intc*intc=data?data->chip_data:NULL;
	unsigned bank,bit;
	if(unlikely(!intc||data->hwirq>=BCM_ARMCTRL_IRQ_COUNT))return;
	bank=(unsigned)data->hwirq/BCM_ARMCTRL_IRQS_PER_BANK;
	bit=(unsigned)data->hwirq%BCM_ARMCTRL_IRQS_PER_BANK;
	bcm_armctrl_write(
		intc,enable?bcm_armctrl_enable_offsets[bank]:bcm_armctrl_disable_offsets[bank],BIT(bit)
	);
}

static void bcm_armctrl_enable(irq_data*data){
	bcm_armctrl_set_enabled(data,true);
}

static void bcm_armctrl_disable(irq_data*data){
	bcm_armctrl_set_enabled(data,false);
}

static int bcm_armctrl_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_NONE||type==IRQ_TYPE_LEVEL_HIGH?0:ENOTSUP;
}

static int bcm_armctrl_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	uint32_t bank,line;
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=2))return EINVAL;
	bank=spec->param[0],line=spec->param[1];
	if(bank>=BCM_ARMCTRL_BANKS||line>=BCM_ARMCTRL_IRQS_PER_BANK)return ERANGE;
	if(bank==0&&line>=BCM_ARMCTRL_BANK0_IRQS)return ERANGE;
	*hwirq=bank*BCM_ARMCTRL_IRQS_PER_BANK+line,*type=IRQ_TYPE_NONE;
	return 0;
}

static int bcm_armctrl_map(irq_domain*domain,irq_data*data){
	bcm_armctrl_intc*intc=domain?domain->host_data:NULL;
	unsigned bank,line;
	if(unlikely(!intc||!data||data->hwirq>=BCM_ARMCTRL_IRQ_COUNT))return EINVAL;
	bank=(unsigned)data->hwirq/BCM_ARMCTRL_IRQS_PER_BANK;
	line=(unsigned)data->hwirq%BCM_ARMCTRL_IRQS_PER_BANK;
	if(bank==0&&line>=BCM_ARMCTRL_BANK0_IRQS)return ERANGE;
	data->chip=&intc->chip,data->chip_data=intc;
	return 0;
}

static const irq_domain_ops bcm_armctrl_domain_ops={
	.translate=bcm_armctrl_translate,
	.map=bcm_armctrl_map,
};

static uint64_t bcm_armctrl_next(bcm_armctrl_intc*intc){
	uint32_t pending=bcm_armctrl_read(intc,BCM_ARMCTRL_PENDING0);
	unsigned index;
	if(!pending)return UINT64_MAX;
	if(pending&BCM_ARMCTRL_BANK0_MASK)
		return (unsigned)__builtin_ctz(pending&BCM_ARMCTRL_BANK0_MASK);
	if(pending&BCM_ARMCTRL_SHORTCUT1_MASK){
		index=(unsigned)__builtin_ctz(pending>>BCM_ARMCTRL_SHORTCUT_SHIFT);
		return BCM_ARMCTRL_IRQS_PER_BANK+bcm_armctrl_shortcuts[index];
	}
	if(pending&BCM_ARMCTRL_SHORTCUT2_MASK){
		index=(unsigned)__builtin_ctz(pending>>BCM_ARMCTRL_SHORTCUT_SHIFT);
		return 2U*BCM_ARMCTRL_IRQS_PER_BANK+bcm_armctrl_shortcuts[index];
	}
	if(pending&BCM_ARMCTRL_BANK1_PENDING){
		pending=bcm_armctrl_read(intc,BCM_ARMCTRL_PENDING1);
		return pending?BCM_ARMCTRL_IRQS_PER_BANK+(unsigned)__builtin_ctz(pending):UINT64_MAX;
	}
	if(pending&BCM_ARMCTRL_BANK2_PENDING){
		pending=bcm_armctrl_read(intc,BCM_ARMCTRL_PENDING2);
		return pending?2U*BCM_ARMCTRL_IRQS_PER_BANK+(unsigned)__builtin_ctz(pending):UINT64_MAX;
	}
	return UINT64_MAX;
}

static bool bcm_armctrl_cascade(unsigned irq,void*arg){
	bcm_armctrl_intc*intc=arg;
	bool seen=false;
	(void)irq;
	if(unlikely(!intc||!intc->domain))return false;
	for(unsigned count=0;count<BCM_ARMCTRL_IRQ_COUNT;count++){
		uint64_t hwirq=bcm_armctrl_next(intc);
		if(hwirq==UINT64_MAX)break;
		(void)irq_dispatch_domain(intc->domain,hwirq,hwirq);
		seen=true;
	}
	return seen;
}

static int bcm_armctrl_create_mappings(bcm_armctrl_intc*intc){
	for(unsigned bank=0;bank<BCM_ARMCTRL_BANKS;bank++){
		unsigned count=bank==0?BCM_ARMCTRL_BANK0_IRQS:BCM_ARMCTRL_IRQS_PER_BANK;
		for(unsigned line=0;line<count;line++){
			unsigned irq;
			int r=irq_domain_create_mapping(
				intc->domain,bank*BCM_ARMCTRL_IRQS_PER_BANK+line,IRQ_TYPE_NONE,&irq
			);
			if(r)return r;
		}
	}
	return 0;
}

static int bcm_armctrl_probe(device*dev){
	bcm_armctrl_intc*intc;
	irq_data*parent_data;
	irq_domain*parent;
	irq_type parent_type;
	unsigned parent_irq;
	int r;
	if(unlikely(!dev||!(intc=dev->data)||!dev->res||dev->res->length<0x28U))return ENODEV;
	if((r=of_irq_get(&dev->of,0,&parent_irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(parent_irq))||!(parent=parent_data->domain))return EPROBE_DEFER;
	intc->dev=dev,intc->base=(uint8_t*)(uintptr_t)dev->res->base,intc->parent_irq=parent_irq;
	spinlock_init(&intc->lock);
	intc->chip=(irq_chip){
		.name="bcm2836-armctrl",
		.data=intc,
		.enable=bcm_armctrl_enable,
		.disable=bcm_armctrl_disable,
		.set_type=bcm_armctrl_set_type,
	};
	intc->domain=irq_domain_create(
		"bcm2836-armctrl",of_node_get_fdt(&dev->of),dev->of.node,
		BCM_ARMCTRL_IRQ_COUNT,&intc->chip,&bcm_armctrl_domain_ops,intc,parent,0
	);
	if(!intc->domain)return errno?:ENOMEM;
	for(unsigned bank=0;bank<BCM_ARMCTRL_BANKS;bank++)
		bcm_armctrl_write(intc,bcm_armctrl_disable_offsets[bank],UINT32_MAX);
	bcm_armctrl_write(intc,BCM_ARMCTRL_FIQ_CONTROL,0);
	if((r=bcm_armctrl_create_mappings(intc))!=0)goto fail_domain;
	if((r=irq_register(parent_irq,bcm_armctrl_cascade,intc,"bcm2836-armctrl"))!=0)goto fail_mappings;
	if(parent_type!=IRQ_TYPE_NONE)(void)irq_set_type(parent_irq,parent_type);
	irq_enable(parent_irq);
	dev_info(dev,"BCM2836 ARMCTRL interrupt controller on IRQ %u",parent_irq);
	return 0;

fail_mappings:
	(void)irq_domain_dispose_mappings(intc->domain);
fail_domain:
	(void)irq_domain_remove(intc->domain),intc->domain=NULL;
	return r;
}

static const of_match bcm_armctrl_of_match[]={
	{"brcm,bcm2835-armctrl-ic",NULL},
	{"brcm,bcm2836-armctrl-ic",NULL},
	{NULL,NULL},
};

static driver bcm_armctrl_driver={
	.id="bcm2836-armctrl-intc",
	.name="Broadcom BCM2835/BCM2836 ARMCTRL interrupt controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(bcm_armctrl_intc),
	.probe=bcm_armctrl_probe,
	.of=(of_match*)bcm_armctrl_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(bcm_armctrl_driver);
