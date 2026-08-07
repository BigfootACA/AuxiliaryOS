/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI MSI controller lookup and single-vector programming
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/spinlock.h>
#include<kernel/pci.h>

struct msi_controller{
	struct msi_controller*next;
	fdt tree;
	int node;
	const struct pci_msi_ops*ops;
	void*data;
};

static struct msi_controller*controllers;
static spinlock msi_lock=spinlock_initiator;

int pci_msi_controller_register(
	void*tree,int node,const struct pci_msi_ops*ops,void*data
){
	struct msi_controller*c;
	if(unlikely(!tree||node<0||!ops||!ops->alloc||!ops->free))RET(EINVAL);
	if(unlikely(!(c=zalloc(sizeof(*c)))))RET(ENOMEM);
	c->tree=tree,c->node=node,c->ops=ops,c->data=data;
	spinlock_lock(&msi_lock);
	for(struct msi_controller*i=controllers;i;i=i->next)
		if(i->tree==tree&&i->node==node){
			spinlock_unlock(&msi_lock);
			free(c);
			RET(EEXIST);
		}
	c->next=controllers,controllers=c;
	spinlock_unlock(&msi_lock);
	return 0;
}

static struct msi_controller*find_controller(fdt tree,int node){
	struct msi_controller*c;
	spinlock_lock(&msi_lock);
	for(c=controllers;c;c=c->next)
		if(c->tree==tree&&c->node==node)break;
	spinlock_unlock(&msi_lock);
	return c;
}

int pci_msi_controller_alloc(
	void*tree,int node,uint32_t devid,uint32_t event,unsigned*irq,
	uint64_t*address,uint32_t*message
){
	struct msi_controller*c;
	if(unlikely(!tree||node<0||!irq||!address||!message))RET(EINVAL);
	if(!(c=find_controller(tree,node)))RET(EPROBE_DEFER);
	if(c->ops->alloc_event)
		return c->ops->alloc_event(c->data,devid,event,irq,address,message);
	if(event)RET(ENOTSUP);
	return c->ops->alloc(c->data,devid,irq,address,message);
}

void pci_msi_controller_free(void*tree,int node,unsigned irq){
	struct msi_controller*c;
	if(!tree||node<0)return;
	if((c=find_controller(tree,node))&&c->ops->free)c->ops->free(c->data,irq);
}

static struct msi_controller*resolve_msi(pci_dev*dev,uint32_t*devid){
	pci_host_bridge*host=dev->bus->domain->host;
	fdt tree=host->of_fdt;
	const fdt32_t*map,*mask,*parent;
	uint32_t rid=((uint32_t)dev->bus->number<<8)|dev->devfn;
	uint32_t rid_mask=0xffff;
	int len,node;
	if(!tree||host->of_node<0)return NULL;
	mask=fdt_getprop(tree,host->of_node,"msi-map-mask",&len);
	if(mask&&len>=4)rid_mask=fdt32_to_cpu(*mask);
	rid&=rid_mask;
	map=fdt_getprop(tree,host->of_node,"msi-map",&len);
	while(map&&len>=16){
		uint32_t base=fdt32_to_cpu(map[0]);
		uint32_t phandle=fdt32_to_cpu(map[1]);
		uint32_t msi_base=fdt32_to_cpu(map[2]);
		uint32_t count=fdt32_to_cpu(map[3]);
		if(rid>=base&&rid-base<count){
			node=fdt_node_offset_by_phandle(tree,phandle);
			if(node<0)return NULL;
			*devid=msi_base+(rid-base);
			return find_controller(tree,node);
		}
		map+=4,len-=16;
	}
	parent=fdt_getprop(tree,host->of_node,"msi-parent",&len);
	if(!parent||len<4)return NULL;
	node=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*parent));
	*devid=rid;
	return node<0?NULL:find_controller(tree,node);
}

static int program_msi(
	pci_dev*dev,int cap,unsigned irq,uint64_t address,uint32_t message
){
	uint16_t control;
	unsigned data_reg;
	CHKRET(pci_read_config_word(dev,cap+2,&control));
	pci_write_config_word(dev,cap+2,control&~1U);
	if(address>UINT32_MAX&&!(control&BIT(7)))RET(ENOTSUP);
	CHKRET(pci_write_config_dword(dev,cap+4,(uint32_t)address));
	if(control&BIT(7)){
		CHKRET(pci_write_config_dword(dev,cap+8,address>>32));
		data_reg=cap+12;
	}else data_reg=cap+8;
	CHKRET(pci_write_config_word(dev,data_reg,(uint16_t)message));
	control&=~(7U<<4);
	CHKRET(pci_write_config_word(dev,cap+2,control|1));
	dev->irq=irq;
	return 0;
}

int pci_alloc_irq_vectors(pci_dev*dev,unsigned min,unsigned max,unsigned flags){
	struct msi_controller*c;
	uint64_t address;
	uint32_t message,devid=0;
	unsigned irq;
	int cap,r;
	if(unlikely(!dev||!min||min>max))RET(EINVAL);
	if(dev->irq_mode)RET(EBUSY);
	if((flags&PCI_IRQ_MSI)&&min<=1){
		cap=pci_find_capability(dev,PCI_CAP_ID_MSI);
		c=cap?resolve_msi(dev,&devid):NULL;
		if(c){
			r=c->ops->alloc(c->data,devid,&irq,&address,&message);
			if(r==0){
				r=program_msi(dev,cap,irq,address,message);
				if(r==0){
					dev->irq_mode=PCI_IRQ_MSI,dev->msi_irq=irq;
					dev->msi_controller=c;
					return 1;
				}
				c->ops->free(c->data,irq);
			}
			if(!(flags&PCI_IRQ_LEGACY))return r;
		}
	}
	if((flags&PCI_IRQ_LEGACY)&&dev->legacy_irq>=0&&min<=1){
		dev->irq=dev->legacy_irq,dev->irq_mode=PCI_IRQ_LEGACY;
		return 1;
	}
	RET(ENOSPC);
}

int pci_irq_vector(pci_dev*dev,unsigned vector){
	if(!dev||!dev->irq_mode||vector)return EINVAL;
	return dev->irq;
}

void pci_free_irq_vectors(pci_dev*dev){
	if(!dev||!dev->irq_mode)return;
	if(dev->irq_mode==PCI_IRQ_MSI){
		int cap=pci_find_capability(dev,PCI_CAP_ID_MSI);
		uint16_t control;
		struct msi_controller*c=dev->msi_controller;
		if(cap&&pci_read_config_word(dev,cap+2,&control)==0)
			pci_write_config_word(dev,cap+2,control&~1U);
		if(c)c->ops->free(c->data,dev->msi_irq);
	}
	dev->irq_mode=0,dev->msi_irq=0,dev->msi_controller=NULL;
	dev->irq=dev->legacy_irq;
}
