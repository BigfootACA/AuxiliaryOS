/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom L2 interrupt controller, adapted from Linux irq-brcmstb-l2.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>

#define BRCM_L2_STATUS      0x00
#define BRCM_L2_CLEAR       0x08
#define BRCM_L2_MASK_STATUS 0x0c
#define BRCM_L2_MASK_SET    0x10
#define BRCM_L2_MASK_CLEAR  0x14
#define BRCM_L2_LINES       32U

typedef struct brcm_l2_intc{
	device*dev;
	uint8_t*base;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
	unsigned parent_irq;
}brcm_l2_intc;

static inline uint32_t brcm_l2_read(brcm_l2_intc*l2,unsigned reg){
	return mmio_read32(l2->base+reg);
}

static inline void brcm_l2_write(brcm_l2_intc*l2,unsigned reg,uint32_t value){
	mmio_write32(l2->base+reg,value);
}

static void brcm_l2_enable(irq_data*data){
	brcm_l2_intc*l2=data?data->chip_data:NULL;
	if(unlikely(!l2||data->hwirq>=BRCM_L2_LINES))return;
	spinlock_lock(&l2->lock);
	brcm_l2_write(l2,BRCM_L2_CLEAR,BIT(data->hwirq));
	brcm_l2_write(l2,BRCM_L2_MASK_CLEAR,BIT(data->hwirq));
	spinlock_unlock(&l2->lock);
}

static void brcm_l2_disable(irq_data*data){
	brcm_l2_intc*l2=data?data->chip_data:NULL;
	if(unlikely(!l2||data->hwirq>=BRCM_L2_LINES))return;
	spinlock_lock(&l2->lock);
	brcm_l2_write(l2,BRCM_L2_MASK_SET,BIT(data->hwirq));
	spinlock_unlock(&l2->lock);
}

static void brcm_l2_eoi(irq_data*data,uint64_t token){
	brcm_l2_intc*l2=data?data->chip_data:NULL;
	(void)token;
	if(unlikely(!l2||data->hwirq>=BRCM_L2_LINES))return;
	brcm_l2_write(l2,BRCM_L2_CLEAR,BIT(data->hwirq));
}

static int brcm_l2_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING||
	type==IRQ_TYPE_EDGE_BOTH?0:ENOTSUP;
}

static int brcm_l2_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=1||spec->param[0]>=BRCM_L2_LINES))return EINVAL;
	*hwirq=spec->param[0],*type=IRQ_TYPE_EDGE_RISING;
	return 0;
}

static int brcm_l2_map(irq_domain*domain,irq_data*data){
	brcm_l2_intc*l2=domain?domain->host_data:NULL;
	if(unlikely(!l2||!data||data->hwirq>=BRCM_L2_LINES))return ERANGE;
	data->chip=&l2->chip,data->chip_data=l2;
	return 0;
}

static const irq_domain_ops brcm_l2_domain_ops={
	.translate=brcm_l2_translate,
	.map=brcm_l2_map,
};

static bool brcm_l2_cascade(unsigned irq,void*arg){
	brcm_l2_intc*l2=arg;
	uint32_t pending;
	bool handled=false;
	(void)irq;
	if(unlikely(!l2||!l2->domain))return false;
	pending=brcm_l2_read(l2,BRCM_L2_STATUS)&~brcm_l2_read(l2,BRCM_L2_MASK_STATUS);
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1;
		(void)irq_dispatch_domain(l2->domain,bit,bit);
		handled=true;
	}
	mem_barrier();
	/* A transiently empty edge-latched cascade is still a handled parent. */
	return handled||brcm_l2_read(l2,BRCM_L2_STATUS)==0;
}

static int brcm_l2_probe(device*dev){
	brcm_l2_intc*l2;
	irq_data*parent_data;
	irq_domain*parent;
	irq_type parent_type;
	unsigned parent_irq;
	int r;
	if(unlikely(!dev||!(l2=dev->data)||!dev->res||dev->res->length<0x18))RET(ENODEV);
	l2->dev=dev,l2->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&l2->lock);
	if((r=of_irq_get(&dev->of,0,&parent_irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(parent_irq))||!(parent=parent_data->domain))RET(EPROBE_DEFER);
	l2->chip=(irq_chip){
		.name="brcmstb-l2",
		.data=l2,
		.enable=brcm_l2_enable,
		.disable=brcm_l2_disable,
		.eoi=brcm_l2_eoi,
		.set_type=brcm_l2_set_type,
	};
	l2->domain=irq_domain_create(
		"brcmstb-l2",of_node_get_fdt(&dev->of),dev->of.node,
		BRCM_L2_LINES,&l2->chip,&brcm_l2_domain_ops,l2,parent,0
	);
	if(!l2->domain)return errno?:ENOMEM;
	brcm_l2_write(l2,BRCM_L2_MASK_SET,UINT32_MAX);
	brcm_l2_write(l2,BRCM_L2_CLEAR,UINT32_MAX);
	if((r=irq_domain_create_mappings(l2->domain,0,BRCM_L2_LINES))!=0)
		goto fail_domain;
	if((r=irq_register(parent_irq,brcm_l2_cascade,l2,"brcmstb-l2"))!=0)
		goto fail_mappings;
	if(parent_type!=IRQ_TYPE_NONE)(void)irq_set_type(parent_irq,parent_type);
	l2->parent_irq=parent_irq;
	irq_enable(parent_irq);
	dev_info(dev,"Broadcom L2 interrupt controller on IRQ %u",parent_irq);
	return 0;
fail_mappings:
	(void)irq_domain_dispose_mappings(l2->domain);
fail_domain:
	(void)irq_domain_remove(l2->domain),l2->domain=NULL;
	return r;
}

static const of_match brcm_l2_of_match[]={
	{"brcm,bcm2711-l2-intc",NULL},
	{"brcm,l2-intc",NULL},
	{NULL,NULL},
};

static driver brcm_l2_driver={
	.id="brcmstb-l2-intc",
	.name="Broadcom L2 interrupt controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(brcm_l2_intc),
	.probe=brcm_l2_probe,
	.of=(of_match*)brcm_l2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(brcm_l2_driver);
