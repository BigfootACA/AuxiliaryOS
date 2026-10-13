/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner system-control NMI controller, adapted from Linux
 * irq-sunxi-nmi.c.
 */

#define TAG "sunxi-nmi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>

#define SUNXI_NMI_LINES          1U
#define SUNXI_NMI_IRQ_BIT        BIT(0)
#define SUNXI_NMI_TYPE_MASK      0x3U

#define SUN6I_NMI_CTRL           0x00U
#define SUN6I_NMI_PENDING        0x04U
#define SUN6I_NMI_ENABLE         0x34U
#define SUN7I_NMI_CTRL           0x00U
#define SUN7I_NMI_PENDING        0x04U
#define SUN7I_NMI_ENABLE         0x08U
#define SUN9I_NMI_CTRL           0x00U
#define SUN9I_NMI_ENABLE         0x04U
#define SUN9I_NMI_PENDING        0x08U

enum sunxi_nmi_source_type{
	SUNXI_NMI_LEVEL_LOW,
	SUNXI_NMI_EDGE_FALLING,
	SUNXI_NMI_LEVEL_HIGH,
	SUNXI_NMI_EDGE_RISING,
};

typedef struct sunxi_nmi_variant{
	uint8_t ctrl;
	uint8_t pending;
	uint8_t enable;
	uint32_t enable_value;
}sunxi_nmi_variant;

typedef struct sunxi_nmi{
	device*dev;
	uint8_t*base;
	const sunxi_nmi_variant*variant;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
	unsigned parent_irq;
	bool parent_registered;
}sunxi_nmi;

static inline uint32_t sunxi_nmi_read(sunxi_nmi*nmi,unsigned offset){
	return mmio_read32(nmi->base+offset);
}

static inline void sunxi_nmi_write(
	sunxi_nmi*nmi,unsigned offset,uint32_t value
){
	mmio_write32(nmi->base+offset,value);
}

static void sunxi_nmi_enable(irq_data*data){
	sunxi_nmi*nmi=data?data->chip_data:NULL;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!nmi||data->hwirq>=SUNXI_NMI_LINES))return;
	flags=spinlock_lock_irqsave(&nmi->lock);
	/* Do not deliver a stale edge when the single child is unmasked. */
	sunxi_nmi_write(nmi,nmi->variant->pending,SUNXI_NMI_IRQ_BIT);
	value=sunxi_nmi_read(nmi,nmi->variant->enable);
	value|=nmi->variant->enable_value|SUNXI_NMI_IRQ_BIT;
	sunxi_nmi_write(nmi,nmi->variant->enable,value);
	spinlock_unlock_irqrestore(&nmi->lock,flags);
}

static void sunxi_nmi_disable(irq_data*data){
	sunxi_nmi*nmi=data?data->chip_data:NULL;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!nmi||data->hwirq>=SUNXI_NMI_LINES))return;
	flags=spinlock_lock_irqsave(&nmi->lock);
	value=sunxi_nmi_read(nmi,nmi->variant->enable);
	value=(value&~SUNXI_NMI_IRQ_BIT)|nmi->variant->enable_value;
	sunxi_nmi_write(nmi,nmi->variant->enable,value);
	spinlock_unlock_irqrestore(&nmi->lock,flags);
}

static void sunxi_nmi_eoi(irq_data*data,uint64_t token){
	sunxi_nmi*nmi=data?data->chip_data:NULL;
	(void)token;
	if(likely(nmi&&data->hwirq<SUNXI_NMI_LINES))
		sunxi_nmi_write(nmi,nmi->variant->pending,SUNXI_NMI_IRQ_BIT);
}

static int sunxi_nmi_set_type(irq_data*data,irq_type type){
	sunxi_nmi*nmi=data?data->chip_data:NULL;
	uint32_t source,value;
	uintn_t flags;
	if(unlikely(!nmi||data->hwirq>=SUNXI_NMI_LINES))return EINVAL;
	switch(type){
		case IRQ_TYPE_EDGE_FALLING:source=SUNXI_NMI_EDGE_FALLING;break;
		case IRQ_TYPE_EDGE_RISING:source=SUNXI_NMI_EDGE_RISING;break;
		case IRQ_TYPE_LEVEL_HIGH:source=SUNXI_NMI_LEVEL_HIGH;break;
		case IRQ_TYPE_LEVEL_LOW:source=SUNXI_NMI_LEVEL_LOW;break;
		default:return EINVAL;
	}
	flags=spinlock_lock_irqsave(&nmi->lock);
	value=sunxi_nmi_read(nmi,nmi->variant->ctrl);
	value=(value&~SUNXI_NMI_TYPE_MASK)|source;
	sunxi_nmi_write(nmi,nmi->variant->ctrl,value);
	spinlock_unlock_irqrestore(&nmi->lock,flags);
	return 0;
}

static int sunxi_nmi_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	uint32_t parsed;
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||(spec->param_count!=1&&spec->param_count!=2)||spec->param[0]>=SUNXI_NMI_LINES))return EINVAL;
	parsed=spec->param_count==2?spec->param[1]&0xfU:IRQ_TYPE_NONE;
	if(
		parsed!=IRQ_TYPE_NONE&&parsed!=IRQ_TYPE_EDGE_RISING&&parsed!=IRQ_TYPE_EDGE_FALLING&&
		parsed!=IRQ_TYPE_LEVEL_HIGH&&parsed!=IRQ_TYPE_LEVEL_LOW
	)return EINVAL;
	*hwirq=spec->param[0],*type=(irq_type)parsed;
	return 0;
}

static int sunxi_nmi_map(irq_domain*domain,irq_data*data){
	sunxi_nmi*nmi=domain?domain->host_data:NULL;
	if(unlikely(!nmi||!data||data->hwirq>=SUNXI_NMI_LINES))return ERANGE;
	data->chip=&nmi->chip,data->chip_data=nmi;
	if(data->type!=IRQ_TYPE_NONE)return sunxi_nmi_set_type(data,data->type);
	return 0;
}

static const irq_domain_ops sunxi_nmi_domain_ops={
	.translate=sunxi_nmi_translate,
	.map=sunxi_nmi_map,
};

static bool sunxi_nmi_cascade(unsigned irq,void*arg){
	sunxi_nmi*nmi=arg;
	(void)irq;
	if(unlikely(!nmi||!nmi->domain))return false;
	/* The parent is dedicated to this one-bit child domain. */
	return irq_dispatch_domain(nmi->domain,0,0);
}

static void sunxi_nmi_cleanup(sunxi_nmi*nmi){
	if(!nmi)return;
	if(nmi->parent_registered){
		(void)irq_unregister_handler(nmi->parent_irq,sunxi_nmi_cascade,nmi);
		nmi->parent_registered=false;
	}
	if(nmi->domain){
		(void)irq_domain_dispose_mappings(nmi->domain);
		(void)irq_domain_remove(nmi->domain);
		nmi->domain=NULL;
	}
	if(nmi->base&&nmi->variant){
		sunxi_nmi_write(nmi,nmi->variant->enable,nmi->variant->enable_value);
		sunxi_nmi_write(nmi,nmi->variant->pending,SUNXI_NMI_IRQ_BIT);
	}
}

static int sunxi_nmi_probe(device*dev){
	sunxi_nmi*nmi;
	irq_data*parent_data;
	irq_domain*parent_domain;
	irq_type parent_type;
	unsigned required,parent_irq;
	int r;
	if(unlikely(!dev||!(nmi=dev->data)||!dev->res||!dev->of.match))return ENODEV;
	nmi->variant=dev->of.match->data;
	if(unlikely(!nmi->variant))return ENODEV;
	required=MAX(nmi->variant->ctrl,MAX(nmi->variant->pending,nmi->variant->enable))+sizeof(uint32_t);
	if(dev->res->length<required)return ERANGE;
	nmi->dev=dev,nmi->base=(uint8_t*)(uintn_t)dev->res->base;
	spinlock_init(&nmi->lock);
	if((r=of_irq_get(&dev->of,0,&parent_irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(parent_irq))||!(parent_domain=parent_data->domain))return EPROBE_DEFER;
	nmi->chip=(irq_chip){
		.name="sunxi-nmi",
		.data=nmi,
		.enable=sunxi_nmi_enable,
		.disable=sunxi_nmi_disable,
		.eoi=sunxi_nmi_eoi,
		.set_type=sunxi_nmi_set_type,
	};
	nmi->domain=irq_domain_create(
		"sunxi-nmi",
		of_node_get_fdt(&dev->of),dev->of.node,SUNXI_NMI_LINES,
		&nmi->chip,&sunxi_nmi_domain_ops,nmi,parent_domain,0
	);
	if(!nmi->domain)return errno?:ENOMEM;
	sunxi_nmi_write(nmi,nmi->variant->enable,nmi->variant->enable_value);
	sunxi_nmi_write(nmi,nmi->variant->pending,SUNXI_NMI_IRQ_BIT);
	if((r=irq_domain_create_mapping(nmi->domain,0,IRQ_TYPE_NONE,&required))!=0)goto fail;
	if((r=irq_register(parent_irq,sunxi_nmi_cascade,nmi,"sunxi-nmi"))!=0)
		goto fail;
	nmi->parent_irq=parent_irq,nmi->parent_registered=true;
	if(parent_type!=IRQ_TYPE_NONE&&
	(r=irq_set_type(parent_irq,parent_type))!=0&&r!=ENOTSUP)goto fail;
	irq_enable(parent_irq);
	dev_info(dev,"Allwinner NMI controller on IRQ %u",parent_irq);
	return 0;
fail:
	sunxi_nmi_cleanup(nmi);
	return r;
}

static int sunxi_nmi_remove(device*dev){
	sunxi_nmi*nmi=dev?dev->data:NULL;
	int r;
	if(!nmi)return 0;
	if(nmi->domain){
		if((r=irq_domain_dispose_mappings(nmi->domain))!=0)return r;
	}
	if(nmi->parent_registered){
		irq_disable(nmi->parent_irq);
		if((r=irq_unregister_handler(nmi->parent_irq,sunxi_nmi_cascade,nmi))!=0&&r!=ENOENT)return r;
		nmi->parent_registered=false;
	}
	if(nmi->domain){
		if((r=irq_domain_remove(nmi->domain))!=0)return r;
		nmi->domain=NULL;
	}
	if(nmi->base&&nmi->variant){
		sunxi_nmi_write(nmi,nmi->variant->enable,nmi->variant->enable_value);
		sunxi_nmi_write(nmi,nmi->variant->pending,SUNXI_NMI_IRQ_BIT);
	}
	return 0;
}

static const sunxi_nmi_variant sun6i_nmi_data={
	.ctrl=SUN6I_NMI_CTRL,
	.pending=SUN6I_NMI_PENDING,
	.enable=SUN6I_NMI_ENABLE,
};
static const sunxi_nmi_variant sun7i_nmi_data={
	.ctrl=SUN7I_NMI_CTRL,
	.pending=SUN7I_NMI_PENDING,
	.enable=SUN7I_NMI_ENABLE,
};
static const sunxi_nmi_variant sun9i_nmi_data={
	.ctrl=SUN9I_NMI_CTRL,
	.pending=SUN9I_NMI_PENDING,
	.enable=SUN9I_NMI_ENABLE,
};
static const sunxi_nmi_variant sun55i_a523_nmi_data={
	.ctrl=SUN9I_NMI_CTRL,
	.pending=SUN9I_NMI_PENDING,
	.enable=SUN9I_NMI_ENABLE,
	.enable_value=BIT(31),
};

static const of_match sunxi_nmi_matches[]={
	{"allwinner,sun6i-a31-sc-nmi",&sun6i_nmi_data},
	{"allwinner,sun7i-a20-sc-nmi",&sun7i_nmi_data},
	{"allwinner,sun9i-a80-nmi",&sun9i_nmi_data},
	{"allwinner,sun55i-a523-nmi",&sun55i_a523_nmi_data},
	{NULL,NULL},
};

static driver sunxi_nmi_driver={
	.id="sunxi-nmi",
	.name="Allwinner NMI controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(sunxi_nmi),
	.probe=sunxi_nmi_probe,
	.remove=sunxi_nmi_remove,
	.of=(of_match*)sunxi_nmi_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sunxi_nmi_driver);
