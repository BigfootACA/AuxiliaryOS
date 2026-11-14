/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "gic-its"
#include"gic-v3-its-internal.h"
#include<kernel/core/of.h>

static gic_its*its_nodes;
static spinlock its_nodes_lock=spinlock_initiator;

void gic_its_cpu_init(gic_v3*gic,unsigned cpu_index){
	gic_its*its;
	/* Nodes are published once after a successful probe and never removed. */
	for(its=__atomic_load_n(&its_nodes,__ATOMIC_ACQUIRE);its;its=its->next)
		if(its->gic==gic)(void)its_map_collection(its,cpu_index);
}

static void its_release_probe(gic_its*its){
	if(!its)return;
	if(its->base){
		mmio_write32((uint8_t*)its->base+GITS_CTLR,0);
		(void)its_wait_ctlr(its,GITS_CTLR_QUIESCENT,true);
	}
	if(its->cmdq)dma_free_coherent(its->dev,GITS_CMDQ_SIZE,its->cmdq,its->cmdq_dma);
	its->cmdq=NULL;
	for(unsigned i=0;i<GITS_BASER_COUNT;i++)if(its->tables[i].cpu){
		dma_free_coherent(its->dev,its->tables[i].size,its->tables[i].cpu,its->tables[i].dma);
		its->tables[i].cpu=NULL;
	}
	if(its->domain)(void)irq_domain_remove(its->domain);
	its->domain=NULL;
	free(its->collection_target),free(its->collection_mapped);
	its->collection_target=NULL,its->collection_mapped=NULL;
}

static int gic_its_probe(device*dev){
	gic_its*its;
	irq_domain*parent;
	fdt tree;
	int parent_node,r;
	uint32_t pidr2;
	uintn_t flags;
	if(unlikely(!dev||!(its=dev->data)||!dev->res||dev->res->length<=GITS_TRANSLATER))return EINVAL;
	if(dev->acpi){
		tree=NULL,parent_node=-1;
		parent=irq_get_primary_domain();
		if(!parent)return EPROBE_DEFER;
		its->dev=dev,its->gic=parent->host_data;
	}else{
		tree=of_node_get_fdt(&dev->of);
		parent_node=of_parent_offset(tree,dev->of.node);
		if(parent_node<0)return EPROBE_DEFER;
		parent=irq_domain_find(tree,parent_node);
		if(!parent)return EPROBE_DEFER;
		its->dev=dev,its->gic=parent->host_data;
	}
	if(!its->gic)return ENODEV;
	its->base=(void*)(uintn_t)dev->res->base,its->phys=dev->res->real;
	pidr2=mmio_read32((uint8_t*)its->base+GITS_PIDR2)&0xf0U;
	if(pidr2!=0x30U&&pidr2!=0x40U)return ENODEV;
	its->typer=mmio_read64((uint8_t*)its->base+GITS_TYPER);
	if(!(its->typer&GITS_TYPER_PLPIS))return ENOTSUP;
	its->ite_size=(unsigned)((its->typer>>4)&0xfU)+1U;
	its->event_bits=(unsigned)((its->typer>>8)&0x1fU)+1U;
	its->device_bits=(unsigned)((its->typer>>13)&0x1fU)+1U;
	spinlock_init(&its->lock),spinlock_init(&its->device_lock);
	spinlock_init(&its->collection_lock);
	its->collection_count=ARRAYLEN(cpus_virt_map);
	its->collection_mapped=zalloc(its->collection_count*sizeof(*its->collection_mapped));
	its->collection_target=zalloc(its->collection_count*sizeof(*its->collection_target));
	if(!its->collection_mapped||!its->collection_target){
		r=ENOMEM;
		goto fail;
	}
	if((r=gic_v3_lpi_prepare(its->gic))!=0)goto fail;
	its->chip=(irq_chip){
		.name="gic-its",
		.data=its,
		.ack=its_ack,
		.eoi=its_eoi,
		.enable=its_enable,
		.disable=its_disable,
		.set_type=its_set_type,
		.set_affinity=its_set_affinity,
	};
	its->domain=irq_domain_create(
		"gic-its",tree,dev->acpi?-1:dev->of.node,IRQ_COUNT,&its->chip,&its_domain_ops,
		its,parent,IRQ_DOMAIN_MSI|(dev->acpi?IRQ_DOMAIN_UNANCHORED:0)
	);
	if(!its->domain){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=its_setup_hardware(its))!=0)goto fail;
	for(unsigned i=0;i<its->collection_count;i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)
		(void)its_map_collection(its,i);
	if(dev->acpi){
		if((r=pci_msi_controller_register_acpi(&its_msi_ops,its))!=0)
			goto fail;
	}else if((r=pci_msi_controller_register(tree,dev->of.node,&its_msi_ops,its))!=0)
		goto fail;
	flags=spinlock_lock_irqsave(&its_nodes_lock);
	its->next=its_nodes;
	__atomic_store_n(&its_nodes,its,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&its_nodes_lock,flags);
	dev_info(dev,"GIC ITS: %u DeviceID bits, %u EventID bits",its->device_bits,its->event_bits);
	return 0;

fail:
	its_release_probe(its);
	return r;
}

static const char gic_its_name[]="ARM GIC Interrupt Translation Service";
static const of_match gic_its_of_match[]={
	{"arm,gic-v3-its",gic_its_name},
	{NULL,NULL},
};

static driver gic_its_driver={
	.id="gic-v3-its",
	.name="ARM GICv3/v4 ITS",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_its),
	.probe=gic_its_probe,
	.of=(of_match*)gic_its_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(gic_its_driver);
