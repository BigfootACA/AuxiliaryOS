/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * ARM GICv2m MSI frame
 */

#define TAG "gic-v2m"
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
#include<kernel/pci/pci.h>

#define V2M_MSI_TYPER       0x008
#define V2M_MSI_SETSPI_NS   0x040

struct gic_v2m{
	device*dev;
	void*base;
	unsigned first;
	unsigned count;
	uint64_t used[16];
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
};

static irq_data*v2m_parent_data(irq_data*data){
	return data?data->parent_data:NULL;
}

static void v2m_enable(irq_data*data){
	irq_data*parent=v2m_parent_data(data);
	if(parent&&parent->chip&&parent->chip->enable)parent->chip->enable(parent);
}

static void v2m_disable(irq_data*data){
	irq_data*parent=v2m_parent_data(data);
	if(parent&&parent->chip&&parent->chip->disable)parent->chip->disable(parent);
}

static void v2m_eoi(irq_data*data,uint64_t token){
	irq_data*parent=v2m_parent_data(data);
	if(parent&&parent->chip&&parent->chip->eoi)parent->chip->eoi(parent,token);
}

static int v2m_set_type(irq_data*data,irq_type type){
	irq_data*parent=v2m_parent_data(data);
	if(type!=IRQ_TYPE_EDGE_RISING)return ENOTSUP;
	if(!parent||!parent->chip)return ENODEV;
	if(parent->chip->set_type)return parent->chip->set_type(parent,type);
	return 0;
}

static int v2m_set_affinity(irq_data*data,uint64_t cpu_mask){
	irq_data*parent=v2m_parent_data(data);
	if(!parent||!parent->chip)return ENODEV;
	if(parent->chip->set_affinity)
		return parent->chip->set_affinity(parent,cpu_mask);
	return ENOTSUP;
}

static int v2m_domain_map(irq_domain*domain,irq_data*data){
	struct gic_v2m*v=domain->host_data;
	unsigned parent_irq;
	if(!domain->parent)return EPROBE_DEFER;
	parent_irq=irq_find_mapping(domain->parent,data->hwirq);
	if(parent_irq==IRQ_SPURIOUS)return EPROBE_DEFER;
	if(data->hwirq<v->first||data->hwirq-v->first>=v->count)return ERANGE;
	if(!(data->parent_data=irq_get_data(parent_irq)))return EPROBE_DEFER;
	data->chip=&v->chip,data->chip_data=v,data->flags|=IRQ_DATA_MSI;
	return 0;
}

static const irq_domain_ops v2m_domain_ops={.map=v2m_domain_map};

static int v2m_alloc(void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message){
	struct gic_v2m*v=data;
	unsigned virq;
	int r;
	(void)devid;
	if(unlikely(!v||!irq||!address||!message))RET(EINVAL);
	for(unsigned i=0;i<v->count;i++){
		uintn_t flags=spinlock_lock_irqsave(&v->lock);
		if(v->used[i>>6]&(1ULL<<(i&63))){
			spinlock_unlock_irqrestore(&v->lock,flags);
			continue;
		}
		v->used[i>>6]|=1ULL<<(i&63);
		spinlock_unlock_irqrestore(&v->lock,flags);
		r=irq_domain_create_mapping(
			v->domain,v->first+i,IRQ_TYPE_EDGE_RISING,&virq
		);
		if(r){
			flags=spinlock_lock_irqsave(&v->lock);
			v->used[i>>6]&=~(1ULL<<(i&63));
			spinlock_unlock_irqrestore(&v->lock,flags);
			return r;
		}
		(void)irq_set_type(virq,IRQ_TYPE_EDGE_RISING);
		*irq=virq;
		*address=v->dev->res->real+V2M_MSI_SETSPI_NS;
		*message=v->first+i;
		return 0;
	}
	RET(ENOSPC);
}

static void v2m_free(void*data,unsigned irq){
	struct gic_v2m*v=data;
	irq_data*irqd=irq_get_data(irq);
	unsigned i;
	uintn_t flags;
	if(!v||!irqd||irqd->domain!=v->domain||irqd->hwirq<v->first||irqd->hwirq-v->first>=v->count)return;
	i=(unsigned)irqd->hwirq-v->first;
	(void)irq_domain_dispose_mapping(irq);
	flags=spinlock_lock_irqsave(&v->lock);
	v->used[i>>6]&=~(1ULL<<(i&63));
	spinlock_unlock_irqrestore(&v->lock,flags);
}

static const struct pci_msi_ops v2m_ops={
	.alloc=v2m_alloc,
	.free=v2m_free,
};

static int gic_v2m_probe(device*dev){
	uint32_t typer;
	struct gic_v2m*v;
	irq_domain*parent;
	fdt tree;
	int parent_node,r;
	if(unlikely(!dev||!dev->res||dev->res->length<=V2M_MSI_SETSPI_NS))RET(EINVAL);
	v=dev->data,v->dev=dev,v->base=(void*)(uintptr_t)dev->res->base;
	tree=of_node_get_fdt(&dev->of);
	parent_node=fdt_parent_offset(tree,dev->of.node);
	if(parent_node<0)RET(EPROBE_DEFER);
	parent=irq_domain_find(tree,parent_node);
	if(!parent)RET(EPROBE_DEFER);
	spinlock_init(&v->lock);
	typer=mmio_read32((uint8_t*)v->base+V2M_MSI_TYPER);
	v->first=(typer>>16)&0x3ff,v->count=typer&0x3ff;
	if(v->first<IRQ_SPI_BASE||v->first>=IRQ_COUNT||!v->count)RET(ENODEV);
	v->count=MIN(v->count,MIN(IRQ_COUNT-v->first,ARRAYLEN(v->used)*64));
	if(v->first+v->count>parent->hwirq_max)RET(ERANGE);
	v->chip=(irq_chip){
		.name="gic-v2m",
		.data=v,
		.eoi=v2m_eoi,
		.enable=v2m_enable,
		.disable=v2m_disable,
		.set_type=v2m_set_type,
		.set_affinity=v2m_set_affinity,
	};
	v->domain=irq_domain_create(
		"gic-v2m",tree,dev->of.node,v->first+v->count,&v->chip,
		&v2m_domain_ops,v,parent,IRQ_DOMAIN_MSI
	);
	if(!v->domain)RET(errno?:ENOMEM);
	r=pci_msi_controller_register(tree,dev->of.node,&v2m_ops,v);
	if(r){
		(void)irq_domain_remove(v->domain);
		v->domain=NULL;
		return r;
	}
	dev_info(dev,"GICv2m MSI frame: SPI %u-%u",v->first,v->first+v->count-1);
	return 0;
}

static const of_match gic_v2m_of_match[]={
	{"arm,gic-v2m-frame",NULL},
	{NULL,NULL},
};

static driver gic_v2m_driver={
	.id="gic-v2m",
	.name="ARM GICv2m MSI frame",
	.type=DRIVER_INTC,
	.data_size=sizeof(struct gic_v2m),
	.probe=gic_v2m_probe,
	.of=(of_match*)gic_v2m_of_match,
	.features  = {
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(gic_v2m_driver);
