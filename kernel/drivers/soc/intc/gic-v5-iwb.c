/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM GICv5 Interrupt Wire Block.  Wire ownership is configured here; the
 * resulting interrupt is acknowledged by the parent GICv5 domain.
 */

#define TAG "gic-v5-iwb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include<platform.h>

#define IWB_IDR0 0x0000U
#define IWB_CR0 0x0080U
#define IWB_WENABLE_STATUSR 0x00c0U
#define IWB_WENABLER 0x2000U
#define IWB_WTMR 0x4000U
#define IWB_CR0_ENABLE BIT(0)
#define IWB_STATUS_IDLE BIT(0)

typedef struct gic_v5_iwb{
	device*dev;
	void*base;
	unsigned regs;
	unsigned wires;
	fdt tree;
	int msi_node;
	uint32_t devid;
	unsigned*parent_irq;
	irq_chip chip;
	irq_domain*domain;
	spinlock lock;
}gic_v5_iwb;

static int iwb_wait(gic_v5_iwb*iwb){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		if(mmio_read32((uint8_t*)iwb->base+IWB_WENABLE_STATUSR)&IWB_STATUS_IDLE)
			return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static int iwb_set_wire(gic_v5_iwb*iwb,unsigned wire,bool enabled){
	uint32_t value,mask;
	unsigned reg;
	uintn_t flags;
	if(wire>=iwb->wires)return EINVAL;
	reg=wire/32,mask=BIT(wire%32);
	flags=spinlock_lock_irqsave(&iwb->lock);
	value=mmio_read32((uint8_t*)iwb->base+IWB_WENABLER+reg*4);
	if(enabled)value|=mask;else value&=~mask;
	mmio_write32((uint8_t*)iwb->base+IWB_WENABLER+reg*4,value);
	int r=iwb_wait(iwb);
	spinlock_unlock_irqrestore(&iwb->lock,flags);
	return r;
}

static void iwb_enable(irq_data*data){
	gic_v5_iwb*iwb=data->chip_data;
	if(iwb_set_wire(iwb,(unsigned)data->hwirq,true)!=0)return;
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->enable)
		data->parent_data->chip->enable(data->parent_data);
}

static void iwb_disable(irq_data*data){
	gic_v5_iwb*iwb=data->chip_data;
	(void)iwb_set_wire(iwb,(unsigned)data->hwirq,false);
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->disable)
		data->parent_data->chip->disable(data->parent_data);
}

static void iwb_eoi(irq_data*data,uint64_t token){
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->eoi)
		data->parent_data->chip->eoi(data->parent_data,token);
}

static int iwb_set_type(irq_data*data,irq_type type){
	gic_v5_iwb*iwb=data->chip_data;
	uint32_t value,mask;
	unsigned reg=(unsigned)data->hwirq/32;
	uintn_t flags;
	bool level;
	switch(type){
		case IRQ_TYPE_EDGE_RISING:
		case IRQ_TYPE_EDGE_FALLING:level=false;break;
		case IRQ_TYPE_LEVEL_HIGH:
		case IRQ_TYPE_LEVEL_LOW:level=true;break;
		default:return EINVAL;
	}
	if(data->hwirq>=iwb->wires)return ERANGE;
	mask=BIT((unsigned)data->hwirq%32);
	flags=spinlock_lock_irqsave(&iwb->lock);
	value=mmio_read32((uint8_t*)iwb->base+IWB_WTMR+reg*4);
	if(level)value|=mask;else value&=~mask;
	mmio_write32((uint8_t*)iwb->base+IWB_WTMR+reg*4,value);
	spinlock_unlock_irqrestore(&iwb->lock,flags);
	return 0;
}

static int iwb_set_affinity(irq_data*data,uint64_t mask){
	irq_data*parent=data->parent_data;
	if(!parent||!parent->chip||!parent->chip->set_affinity)return ENOTSUP;
	return parent->chip->set_affinity(parent,mask);
}

static int iwb_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	gic_v5_iwb*iwb=domain->host_data;
	if(spec->param_count!=2||spec->param[0]>=iwb->wires||spec->param[1]&~0xfU)return EINVAL;
	*hwirq=spec->param[0],*type=(irq_type)(spec->param[1]&0xfU);
	if(
		*type!=IRQ_TYPE_EDGE_RISING&&*type!=IRQ_TYPE_EDGE_FALLING&&
		*type!=IRQ_TYPE_LEVEL_HIGH&&*type!=IRQ_TYPE_LEVEL_LOW
	)return EINVAL;
	return 0;
}

static int iwb_map(irq_domain*domain,irq_data*data){
	gic_v5_iwb*iwb=domain->host_data;
	uint64_t address;
	uint32_t message;
	unsigned parent_irq;
	int r;
	if(data->hwirq>=iwb->wires)return ERANGE;
	r=pci_msi_controller_alloc(
		iwb->tree,iwb->msi_node,iwb->devid,(uint32_t)data->hwirq,
		&parent_irq,&address,&message
	);
	if(r)return r;
	(void)address,(void)message;
	if(!(data->parent_data=irq_get_data(parent_irq))){
		pci_msi_controller_free(iwb->tree,iwb->msi_node,parent_irq);
		return ENXIO;
	}
	iwb->parent_irq[data->hwirq]=parent_irq;
	data->chip=&iwb->chip,data->chip_data=iwb;
	return iwb_set_type(data,data->type);
}

static void iwb_unmap(irq_domain*domain,irq_data*data){
	gic_v5_iwb*iwb=domain->host_data;
	unsigned wire=(unsigned)data->hwirq;
	if(wire>=iwb->wires||iwb->parent_irq[wire]==IRQ_SPURIOUS)return;
	(void)iwb_set_wire(iwb,wire,false);
	pci_msi_controller_free(iwb->tree,iwb->msi_node,iwb->parent_irq[wire]);
	iwb->parent_irq[wire]=IRQ_SPURIOUS;
}

static const irq_domain_ops iwb_domain_ops={
	.translate=iwb_translate,
	.map=iwb_map,
	.unmap=iwb_unmap,
};

static int gicv5_iwb_probe(device*dev){
	gic_v5_iwb*iwb;
	of_phandle_args args;
	irq_domain*parent;
	uint32_t idr,cr;
	int r;
	if(unlikely(!dev||!(iwb=dev->data)||!dev->res||dev->res->length<0x5000))return EINVAL;
	iwb->dev=dev,iwb->tree=of_node_get_fdt(&dev->of);
	iwb->base=(void*)(uintn_t)dev->res->base;
	spinlock_init(&iwb->lock);
	idr=mmio_read32((uint8_t*)iwb->base+IWB_IDR0);
	iwb->regs=(idr&0x7ffU)+1U,iwb->wires=iwb->regs*32U;
	cr=mmio_read32((uint8_t*)iwb->base+IWB_CR0);
	if(!(cr&IWB_CR0_ENABLE))return ENODEV;
	for(unsigned i=0;i<iwb->regs;i++)
		mmio_write32((uint8_t*)iwb->base+IWB_WENABLER+i*4,0);
	if((r=iwb_wait(iwb))!=0)return r;
	r=of_parse_phandle_with_args(&dev->of,"msi-parent","#msi-cells",0,&args);
	if(r)return r;
	if(args.args_count<1)return EINVAL;
	iwb->msi_node=args.node.node,iwb->devid=args.args[0];
	if(!(parent=irq_get_primary_domain()))return EPROBE_DEFER;
	if(!(iwb->parent_irq=zalloc(iwb->wires*sizeof(*iwb->parent_irq))))return ENOMEM;
	for(unsigned i=0;i<iwb->wires;i++)iwb->parent_irq[i]=IRQ_SPURIOUS;
	iwb->chip=(irq_chip){
		.name="gic-v5-iwb",
		.data=iwb,
		.eoi=iwb_eoi,
		.enable=iwb_enable,
		.disable=iwb_disable,
		.set_type=iwb_set_type,
		.set_affinity=iwb_set_affinity,
	};
	iwb->domain=irq_domain_create(
		"gic-v5-iwb",iwb->tree,dev->of.node,iwb->wires,&iwb->chip,
		&iwb_domain_ops,iwb,parent,0
	);
	if(!iwb->domain){
		free(iwb->parent_irq),iwb->parent_irq=NULL;
		return errno?:ENOMEM;
	}
	dev_info(dev,"GICv5 IWB: %u wires",iwb->wires);
	return 0;
}

static const char gic_v5_iwb_name[]="ARM GICv5 IWB";
static const of_match gic_v5_iwb_of_match[]={
	{"arm,gic-v5-iwb",gic_v5_iwb_name},
	{NULL,NULL},
};

static driver gic_v5_iwb_driver={
	.id="arm-gic-v5-iwb",
	.name="ARM GICv5 Interrupt Wire Block",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v5_iwb),
	.probe=gicv5_iwb_probe,
	.of=(of_match*)gic_v5_iwb_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(gic_v5_iwb_driver);
