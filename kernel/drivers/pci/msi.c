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
#include<kernel/mmio.h>
#include<kernel/pci.h>
#include<platform.h>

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

#define PCI_MSIX_FLAGS_QSIZE      0x07ffU
#define PCI_MSIX_FLAGS_MASKALL    BIT(14)
#define PCI_MSIX_FLAGS_ENABLE     BIT(15)
#define PCI_MSIX_ENTRY_MASK       BIT(0)

static int msix_info(
	pci_dev*dev,int cap,unsigned*bar,uint64_t*offset,unsigned*count
){
	uint16_t control;
	uint32_t table;
	uint64_t length,bytes;
	if(unlikely(!dev||cap<0||!bar||!offset||!count))RET(EINVAL);
	CHKRET(pci_read_config_word(dev,cap+2,&control));
	CHKRET(pci_read_config_dword(dev,cap+4,&table));
	*bar=table&7U;
	*offset=table&~7U;
	*count=(control&PCI_MSIX_FLAGS_QSIZE)+1U;
	if(*bar>=PCI_NUM_BARS||!*count)RET(EINVAL);
	length=pci_resource_len(dev,*bar);
	if(*offset>length||*count>SIZE_MAX/16U||
		(bytes=(uint64_t)*count*16U)>length-*offset)RET(EFAULT);
	if(!pci_iomap(dev,*bar))RET(EFAULT);
	return 0;
}

static int program_msix(
	pci_dev*dev,int cap,unsigned vector,uint64_t address,uint32_t message
){
	unsigned bar,count;
	uint64_t offset,length;
	uint16_t control;
	uint8_t*table;
	int r;
	if((r=msix_info(dev,cap,&bar,&offset,&count))!=0)return r;
	if(vector>=count)return ERANGE;
	length=pci_resource_len(dev,bar);
	if(offset>length||16>length-offset)return EFAULT;
	table=(uint8_t*)pci_iomap(dev,bar)+offset+(size_t)vector*16U;
	CHKRET(pci_read_config_word(dev,cap+2,&control));
	/* Keep the function masked until the complete table entry is visible. */
	control&=~PCI_MSIX_FLAGS_ENABLE;
	control|=PCI_MSIX_FLAGS_MASKALL;
	CHKRET(pci_write_config_word(dev,cap+2,control));
	mmio_write32(table+0,(uint32_t)address);
	mmio_write32(table+4,(uint32_t)(address>>32));
	mmio_write32(table+8,message);
	mmio_write32(table+12,PCI_MSIX_ENTRY_MASK);
	mem_barrier();
	mmio_write32(table+12,0);
	control&=~PCI_MSIX_FLAGS_MASKALL;
	control|=PCI_MSIX_FLAGS_ENABLE;
	CHKRET(pci_write_config_word(dev,cap+2,control));
	dev->irq=dev->msi_irq;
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
	if((flags&PCI_IRQ_MSIX)&&min<=1){
		cap=pci_find_capability(dev,PCI_CAP_ID_MSIX);
		c=cap?resolve_msi(dev,&devid):NULL;
		if(c){
			unsigned count=0,bar=0;
			uint64_t offset=0;
			r=msix_info(dev,cap,&bar,&offset,&count);
			if(!r&&count>=min){
				if(c->ops->alloc_event)
					r=c->ops->alloc_event(
						c->data,devid,0,&irq,&address,&message
					);
				else r=c->ops->alloc(
					c->data,devid,&irq,&address,&message
				);
				if(r==0){
					dev->msi_irq=irq;
					r=program_msix(dev,cap,0,address,message);
					if(r==0){
						dev->irq_mode=PCI_IRQ_MSIX;
						dev->msi_controller=c;
						return 1;
					}
					c->ops->free(c->data,irq);
				}
			}
			if(!(flags&(PCI_IRQ_MSI|PCI_IRQ_LEGACY)))return r;
		}
	}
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
	if(dev->irq_mode==PCI_IRQ_MSIX){
		int cap=pci_find_capability(dev,PCI_CAP_ID_MSIX);
		uint16_t control;
		struct msi_controller*c=dev->msi_controller;
		if(cap&&pci_read_config_word(dev,cap+2,&control)==0)
			pci_write_config_word(dev,cap+2,
				(control&~PCI_MSIX_FLAGS_ENABLE)|PCI_MSIX_FLAGS_MASKALL
			);
		if(c)c->ops->free(c->data,dev->msi_irq);
	}else if(dev->irq_mode==PCI_IRQ_MSI){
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
