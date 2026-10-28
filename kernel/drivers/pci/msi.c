/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI MSI controller lookup and single-vector programming
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/core/driver.h>
#include<kernel/soc/iommu.h>
#include<platform.h>

struct msi_controller{
	struct msi_controller*next;
	fdt tree;
	int node;
	pci_host_bridge*host;
	const struct pci_msi_ops*ops;
	void*data;
	unsigned refs;
	unsigned active_vectors;
	bool registered;
	bool acpi;
};

static struct msi_controller*controllers;
static spinlock msi_lock=spinlock_initiator;

int pci_msi_host_register(pci_host_bridge*host,const struct pci_msi_ops*ops,void*data){
	if(!host||!ops||!ops->alloc||!ops->free)return EINVAL;
	struct msi_controller*c=zalloc(sizeof(*c));
	if(!c)return ENOMEM;
	c->host=host,c->ops=ops,c->data=data,c->registered=true;
	spinlock_lock(&msi_lock);
	for(struct msi_controller*i=controllers;i;i=i->next)if(i->host==host){
		spinlock_unlock(&msi_lock);
		free(c);
		return EEXIST;
	}
	c->next=controllers,controllers=c;
	spinlock_unlock(&msi_lock);
	return 0;
}

int pci_msi_controller_register(
	void*tree,int node,const struct pci_msi_ops*ops,void*data
){
	struct msi_controller*c;
	if(unlikely(!tree||node<0||!ops||!ops->alloc||!ops->free))RET(EINVAL);
	if(unlikely(!(c=zalloc(sizeof(*c)))))RET(ENOMEM);
	c->tree=tree,c->node=node,c->ops=ops,c->data=data,c->registered=true;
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

int pci_msi_controller_register_acpi(
	const struct pci_msi_ops*ops,void*data
){
	struct msi_controller*c;
	if(unlikely(!ops||!ops->alloc||!ops->free))RET(EINVAL);
	if(unlikely(!(c=zalloc(sizeof(*c)))))RET(ENOMEM);
	c->node=-1,c->ops=ops,c->data=data,c->registered=true,c->acpi=true;
	spinlock_lock(&msi_lock);
	for(struct msi_controller*i=controllers;i;i=i->next)
		if(i->acpi){
			spinlock_unlock(&msi_lock);
			free(c);
			RET(EEXIST);
		}
	c->next=controllers,controllers=c;
	spinlock_unlock(&msi_lock);
	return 0;
}

int pci_msi_controller_unregister(void*tree,int node){
	struct msi_controller**at,*c;
	if(unlikely(!tree||node<0))RET(EINVAL);
	spinlock_lock(&msi_lock);
	for(at=&controllers;*at;at=&(*at)->next)
		if((*at)->tree==tree&&(*at)->node==node)break;
	if(!*at){
		spinlock_unlock(&msi_lock);
		RET(ENOENT);
	}
	if(c=*at,c->refs||c->active_vectors){
		spinlock_unlock(&msi_lock);
		RET(EBUSY);
	}
	*at=c->next,c->next=NULL,c->registered=false;
	spinlock_unlock(&msi_lock);
	free(c);
	return 0;
}

static struct msi_controller*controller_get(fdt tree,int node){
	struct msi_controller*c;
	spinlock_lock(&msi_lock);
	for(c=controllers;c;c=c->next)
		if(c->registered&&c->tree==tree&&c->node==node)break;
	if(c){
		if(unlikely(c->refs==UINT_MAX))c=NULL;
		else c->refs++;
	}
	spinlock_unlock(&msi_lock);
	return c;
}

static void controller_put(struct msi_controller*c){
	if(unlikely(!c))return;
	spinlock_lock(&msi_lock);
	WARN_ON(!c->refs);
	if(c->refs)c->refs--;
	spinlock_unlock(&msi_lock);
}

static int controller_vector_get(struct msi_controller*c){
	int r=0;
	spinlock_lock(&msi_lock);
	if(unlikely(!c->registered))r=ENODEV;
	else if(unlikely(c->active_vectors==UINT_MAX))r=EOVERFLOW;
	else c->active_vectors++;
	spinlock_unlock(&msi_lock);
	return r;
}

static void controller_vector_put(struct msi_controller*c){
	if(unlikely(!c))return;
	spinlock_lock(&msi_lock);
	WARN_ON(!c->active_vectors);
	if(c->active_vectors)c->active_vectors--;
	spinlock_unlock(&msi_lock);
}

int pci_msi_controller_alloc(
	void*tree,int node,uint32_t devid,uint32_t event,unsigned*irq,
	uint64_t*address,uint32_t*message
){
	struct msi_controller*c;
	int r;
	if(unlikely(!tree||node<0||!irq||!address||!message))RET(EINVAL);
	if(!(c=controller_get(tree,node)))RET(EPROBE_DEFER);
	if(c->ops->alloc_event)
		r=c->ops->alloc_event(c->data,devid,event,irq,address,message);
	else if(event)r=ENOTSUP;
	else r=c->ops->alloc(c->data,devid,irq,address,message);
	if(!r&&(r=controller_vector_get(c))!=0)c->ops->free(c->data,*irq);
	controller_put(c);
	return r;
}

void pci_msi_controller_free(void*tree,int node,unsigned irq){
	struct msi_controller*c;
	if(!tree||node<0)return;
	if((c=controller_get(tree,node))){
		if(c->ops->free)c->ops->free(c->data,irq);
		controller_vector_put(c);
		controller_put(c);
	}
}

static struct msi_controller*resolve_msi(pci_dev*dev,uint32_t*devid){
	pci_host_bridge*host=dev->bus->domain->host;
	uint32_t rid=((uint32_t)dev->bus->number<<8)|dev->devfn;
	spinlock_lock(&msi_lock);
	for(struct msi_controller*c=controllers;c;c=c->next)if(c->host==host&&c->registered){
		if(c->refs==UINT_MAX){spinlock_unlock(&msi_lock);return NULL;}
		c->refs++;
		*devid=((uint32_t)dev->bus->number<<8)|dev->devfn;
		spinlock_unlock(&msi_lock);
		return c;
	}
	if(!host->of_fdt||host->of_node<0){
		for(struct msi_controller*c=controllers;c;c=c->next)if(c->acpi&&c->registered){
			if(c->refs==UINT_MAX)break;
			c->refs++;
			*devid=rid;
			spinlock_unlock(&msi_lock);
			return c;
		}
	}
	spinlock_unlock(&msi_lock);
	fdt tree=host->of_fdt;
	const fdt32_t*map,*mask,*parent;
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
			if(of_find_node_offset_by_phandle(tree,phandle,&node)!=0)return NULL;
			*devid=msi_base+(rid-base);
			return controller_get(tree,node);
		}
		map+=4,len-=16;
	}
	/* A present map is authoritative, even when this requester does not match. */
	if(map)return NULL;
	parent=fdt_getprop(tree,host->of_node,"msi-parent",&len);
	if(parent){
		if(len<4)return NULL;
		if(of_find_node_offset_by_phandle(tree,fdt32_to_cpu(*parent),&node)!=0)return NULL;
		*devid=rid;
		return controller_get(tree,node);
	}
	/* DWC hosts without msi-map/msi-parent register iMSI-RX on themselves. */
	*devid=rid;
	return controller_get(tree,host->of_node);
}

static int program_msi(
	pci_dev*dev,int cap,unsigned irq,uint64_t address,uint32_t message
){
	uint16_t control;
	unsigned data_reg;
	CHKRET(pci_read_config_word(dev,cap+2,&control));
	CHKRET(iommu_map_msi(dev->dev,address,control&BIT(7)?UINT64_MAX:UINT32_MAX,&address));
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
	if(*offset>length||(size_t)*count>SIZE_MAX/16U||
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
	if((r=iommu_map_msi(dev->dev,address,UINT64_MAX,&address)))return r;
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
	return 0;
}

static void mask_msix(pci_dev*dev,int cap){
	uint16_t control;
	if(cap>=0&&pci_read_config_word(dev,cap+2,&control)==0)
		(void)pci_write_config_word(
			dev,cap+2,(control&~PCI_MSIX_FLAGS_ENABLE)|PCI_MSIX_FLAGS_MASKALL
		);
}

static int msi_error(int error)
{
	return error < 0 ? -error : error;
}

static int mask_msi_checked(pci_dev *dev, unsigned int cap,
			    uint16_t control, bool masked)
{
	uint32_t value, check, next;
	unsigned int where;
	int r;

	if (!(control & BIT(8)))
		return 0;
	where = cap + (control & BIT(7) ? 16U : 12U);
	r = pci_read_config_dword(dev, where, &value);
	if (r)
		return msi_error(r);
	next = masked ? value | 1U : value & ~1U;
	r = pci_write_config_dword(dev, where, next);
	if (!r)
		r = pci_read_config_dword(dev, where, &check);
	if (r)
		return msi_error(r);
	return check == next ? 0 : EIO;
}

static int disable_msi_checked(pci_dev *dev, unsigned int cap)
{
	uint16_t control, check;
	int r, mask_error;

	r = pci_read_config_word(dev, cap + 2, &control);
	if (r)
		return msi_error(r);
	mask_error = mask_msi_checked(dev, cap, control, true);
	r = pci_write_config_word(dev, cap + 2, control & ~1U);
	if (!r)
		r = pci_read_config_word(dev, cap + 2, &check);
	if (mask_error)
		return mask_error;
	if (r)
		return msi_error(r);
	return check & 1U ? EIO : 0;
}

int pci_free_irq_vectors_checked(pci_dev *dev)
{
	struct msi_controller *controller;
	int r;

	if (!dev)
		return EINVAL;
	if (!dev->irq_mode)
		return 0;
	controller = dev->msi_controller;
	if (!dev->msi_checked || dev->irq_mode != PCI_IRQ_MSI ||
	    dev->msi_vectors != 1 || !dev->msi_irqs || !dev->msi_cap ||
	    !controller || !controller->ops->free_checked)
		return ENOTSUP;
	dev->msi_pending = true;
	r = disable_msi_checked(dev, dev->msi_cap);
	if (r)
		return r;
	r = controller->ops->free_checked(controller->data, dev->msi_irq);
	if (r)
		return msi_error(r);
	controller_vector_put(controller);
	free(dev->msi_irqs);
	dev->msi_irqs = NULL;
	dev->msi_controller = NULL;
	dev->msi_vectors = 0;
	dev->msi_irq = 0;
	dev->msi_cap = 0;
	dev->msi_checked = false;
	dev->msi_pending = false;
	dev->irq_mode = 0;
	dev->irq = dev->legacy_irq;
	return 0;
}

static int program_msi_checked(pci_dev *dev, uint64_t address, uint32_t message)
{
	unsigned int cap = dev->msi_cap, data_reg;
	uint16_t control, check, enable;
	uint32_t value;
	int r;

	r = pci_read_config_word(dev, cap + 2, &control);
	if (r)
		return msi_error(r);
	if (message > UINT16_MAX)
		return ERANGE;
	if (control & 1U)
		return EBUSY;
	r = iommu_map_msi(dev->dev, address, control & BIT(7) ? UINT64_MAX : UINT32_MAX, &address);
	if (r)
		return r;
	r = pci_write_config_dword(dev, cap + 4, (uint32_t)address);
	if (!r)
		r = pci_read_config_dword(dev, cap + 4, &value);
	if (r || value != (uint32_t)address)
		return r ? msi_error(r) : EIO;
	if (control & BIT(7)) {
		r = pci_write_config_dword(dev, cap + 8, address >> 32);
		if (!r)
			r = pci_read_config_dword(dev, cap + 8, &value);
		if (r || value != (uint32_t)(address >> 32))
			return r ? msi_error(r) : EIO;
		data_reg = cap + 12;
	} else {
		data_reg = cap + 8;
	}
	r = pci_write_config_word(dev, data_reg, (uint16_t)message);
	if (!r)
		r = pci_read_config_word(dev, data_reg, &check);
	if (r || check != message)
		return r ? msi_error(r) : EIO;
	enable = (control & ~(7U << 4)) | 1U;
	r = pci_write_config_word(dev, cap + 2, enable);
	if (!r)
		r = pci_read_config_word(dev, cap + 2, &check);
	if (r || check != enable)
		return r ? msi_error(r) : EIO;
	return mask_msi_checked(dev, cap, control, false);
}

int pci_alloc_msi_aligned_checked(pci_dev *dev, unsigned int alignment)
{
	struct msi_controller *controller;
	uint64_t address = 0;
	uint32_t message = 0, devid = 0;
	unsigned int irq = 0, *irqs;
	uint16_t control;
	bool retained = false;
	int cap, r, cleanup;

	if (!dev || !alignment || alignment > UINT16_MAX + 1U ||
	    (alignment & (alignment - 1U)))
		return EINVAL;
	if (dev->removed)
		return ENODEV;
	if (dev->irq_mode || dev->msi_checked)
		return EBUSY;
	cap = pci_find_capability(dev, PCI_CAP_ID_MSI);
	if (!cap)
		return ENOTSUP;
	r = pci_read_config_word(dev, cap + 2, &control);
	if (r)
		return msi_error(r);
	controller = resolve_msi(dev, &devid);
	if (!controller)
		return EPROBE_DEFER;
	if (!controller->ops->free_checked ||
	    (alignment == 1 ? !controller->ops->alloc_checked :
	     !controller->ops->alloc_aligned_checked)) {
		r = ENOTSUP;
		goto put;
	}
	irqs = zalloc(sizeof(*irqs));
	if (!irqs) {
		r = ENOMEM;
		goto put;
	}
	r = disable_msi_checked(dev, cap);
	if (r) {
		free(irqs);
		goto put;
	}
	r = controller_vector_get(controller);
	if (r) {
		free(irqs);
		goto put;
	}
	if (alignment == 1)
		r = controller->ops->alloc_checked(controller->data, devid,
						 &irq, &address, &message, &retained);
	else
		r = controller->ops->alloc_aligned_checked(controller->data, devid, alignment,
							 &irq, &address, &message, &retained);
	r = msi_error(r);
	if (!retained) {
		controller_vector_put(controller);
		free(irqs);
		r = r ? r : EIO;
		goto put;
	}
	irqs[0] = irq;
	dev->irq_mode = PCI_IRQ_MSI;
	dev->msi_irq = irq;
	dev->irq = irq;
	dev->msi_vectors = 1;
	dev->msi_irqs = irqs;
	dev->msi_controller = controller;
	dev->msi_cap = cap;
	dev->msi_checked = true;
	dev->msi_pending = true;
	if (!r && (message & (alignment - 1U)))
		r = EIO;
	if (!r)
		r = program_msi_checked(dev, address, message);
	if (!r) {
		dev->msi_pending = false;
	} else {
		cleanup = pci_free_irq_vectors_checked(dev);
		if (cleanup)
			r = cleanup;
	}
put:
	controller_put(controller);
	return r;
}

int pci_alloc_msi_checked(pci_dev *dev)
{
	return pci_alloc_msi_aligned_checked(dev, 1);
}

int pci_alloc_irq_vectors(pci_dev*dev,unsigned min,unsigned max,unsigned flags){
	struct msi_controller*c;
	uint64_t address;
	uint32_t message,devid=0;
	unsigned irq,vector_count,vector=0;
	unsigned*irqs=NULL;
	int cap,r;
	if(unlikely(!dev||!min||min>max))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	if(dev->irq_mode)RET(EBUSY);
	if(flags&PCI_IRQ_MSIX){
		cap=pci_find_capability(dev,PCI_CAP_ID_MSIX);
		c=cap?resolve_msi(dev,&devid):NULL;
		if(c){
			unsigned count=0,bar=0;
			uint64_t offset=0;
			r=msix_info(dev,cap,&bar,&offset,&count);
			vector_count=MIN(count,max);
			if(!r&&vector_count<min)r=ENOSPC;
			if(!r&&vector_count){
				irqs=zalloc(vector_count*sizeof(*irqs));
				if(!irqs)r=ENOMEM;
			}
			for(vector=0;!r&&vector<vector_count;vector++){
				if(c->ops->alloc_event)
					r=c->ops->alloc_event(
						c->data,devid,vector,&irq,&address,&message
					);
				else if(vector)r=ENOTSUP;
				else r=c->ops->alloc(
					c->data,devid,&irq,&address,&message
					);
				if(r)break;
				if((r=controller_vector_get(c))!=0){
					c->ops->free(c->data,irq);
					break;
				}
				if((r=program_msix(dev,cap,vector,address,message))!=0){
					controller_vector_put(c);
					c->ops->free(c->data,irq);
					break;
				}
				irqs[vector]=irq;
			}
			if(r){
				mask_msix(dev,cap);
				while(vector){
					vector--;
					c->ops->free(c->data,irqs[vector]);
					controller_vector_put(c);
				}
				free(irqs);
				irqs=NULL;
			}else{
				dev->irq_mode=PCI_IRQ_MSIX;
				dev->irq=irqs[0];
				dev->msi_irq=irqs[0];
				dev->msi_irqs=irqs;
				dev->msi_vectors=vector_count;
				dev->msi_controller=c;
				controller_put(c);
				return (int)vector_count;
			}
			controller_put(c);
			if(!(flags&(PCI_IRQ_MSI|PCI_IRQ_LEGACY)))return r;
		}
	}
	if ((flags & PCI_IRQ_MSI) && min <= 1) {
		cap = pci_find_capability(dev, PCI_CAP_ID_MSI);
		c = cap ? resolve_msi(dev, &devid) : NULL;
		if (c) {
			bool checked = c->ops->alloc_checked && c->ops->free_checked;

			controller_put(c);
			if (checked) {
				r = pci_alloc_msi_checked(dev);
				if (!r)
					return 1;
				if (dev->irq_mode || !(flags & PCI_IRQ_LEGACY))
					return r;
				goto legacy;
			}
		}
	}
	if((flags&PCI_IRQ_MSI)&&min<=1){
		cap=pci_find_capability(dev,PCI_CAP_ID_MSI);
		c=cap?resolve_msi(dev,&devid):NULL;
		if(c){
			r=c->ops->alloc(c->data,devid,&irq,&address,&message);
			if(r==0&&(r=controller_vector_get(c))!=0)
				c->ops->free(c->data,irq);
			else if(r==0){
				r=program_msi(dev,cap,irq,address,message);
				if(r==0){
					dev->irq_mode=PCI_IRQ_MSI;
					dev->irq=dev->msi_irq=irq;
					dev->msi_vectors=1;
					dev->msi_controller=c;
					dev->msi_irqs=zalloc(sizeof(*dev->msi_irqs));
					if(!dev->msi_irqs){
						uint16_t control;
						if(pci_read_config_word(dev,cap+2,&control)==0)
							(void)pci_write_config_word(dev,cap+2,control&~1U);
						dev->irq_mode=0;
						dev->msi_vectors=0;
						dev->msi_controller=NULL;
						controller_vector_put(c);
						c->ops->free(c->data,irq);
						controller_put(c);
						RET(ENOMEM);
					}
					dev->msi_irqs[0]=irq;
					controller_put(c);
					return 1;
				}
				controller_vector_put(c);
				c->ops->free(c->data,irq);
			}
			controller_put(c);
			if(!(flags&PCI_IRQ_LEGACY))return r;
		}
	}
legacy:
	if((flags&PCI_IRQ_LEGACY)&&dev->legacy_irq>=0&&min<=1){
		dev->irq=dev->legacy_irq,dev->irq_mode=PCI_IRQ_LEGACY;
		return 1;
	}
	RET(ENOSPC);
}

int pci_irq_vector(pci_dev*dev,unsigned vector){
	unsigned irq;
	if(!dev||!dev->irq_mode)return -EINVAL;
	if (dev->msi_pending)
		return -EBUSY;
	if(vector>=dev->msi_vectors&&dev->irq_mode!=PCI_IRQ_LEGACY)return -EINVAL;
	if(dev->irq_mode==PCI_IRQ_LEGACY)irq=dev->irq;
	else irq=dev->msi_irqs[vector];
	if(irq>INT_MAX)return -ERANGE;
	return (int)irq;
}

void pci_free_irq_vectors(pci_dev*dev){
	if(!dev||!dev->irq_mode)return;
	if (dev->msi_checked) {
		(void)pci_free_irq_vectors_checked(dev);
		return;
	}
	if(dev->irq_mode==PCI_IRQ_MSIX){
		int cap=pci_find_capability(dev,PCI_CAP_ID_MSIX);
		struct msi_controller*c=dev->msi_controller;
		if(cap>=0)mask_msix(dev,cap);
		if(c){
			for(unsigned vector=0;vector<dev->msi_vectors;vector++){
				c->ops->free(c->data,dev->msi_irqs[vector]);
				controller_vector_put(c);
			}
		}
	}else if(dev->irq_mode==PCI_IRQ_MSI){
		int cap=pci_find_capability(dev,PCI_CAP_ID_MSI);
		uint16_t control;
		struct msi_controller*c=dev->msi_controller;
		if(cap&&pci_read_config_word(dev,cap+2,&control)==0)
			pci_write_config_word(dev,cap+2,control&~1U);
		if(c){
			c->ops->free(c->data,dev->msi_irq);
			controller_vector_put(c);
		}
	}
	free(dev->msi_irqs);
	dev->msi_irqs=NULL;
	dev->msi_vectors=0;
	dev->irq_mode=0,dev->msi_irq=0,dev->msi_controller=NULL;
	dev->irq=dev->legacy_irq;
}
