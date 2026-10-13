/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM GICv5 ITS linear device table and single-vector MSI support.
 */

#define TAG "gic-v5-its"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include<platform.h>
#include"gic-v5.h"

#define ITS_IDR1       0x0004U
#define ITS_IDR2       0x0008U
#define ITS_CR0       0x0080U
#define ITS_CR1       0x0084U
#define ITS_DT_BASER  0x00c0U
#define ITS_DT_CFGR   0x00d0U
#define ITS_DIDR      0x0100U
#define ITS_EIDR      0x0108U
#define ITS_INV_EVENTR 0x010cU
#define ITS_INV_DEVICER 0x0110U
#define ITS_STATUSR   0x0120U
#define ITS_CR0_ENABLE BIT(0)
#define ITS_STATUS_IDLE BIT(0)
#define ITS_DT_BASER_ADDR_MASK 0x00fffffffffffff8ULL
#define ITS_DT_ENTRY_VALID BIT(0)
#define ITS_ITT_ENTRY_VALID BIT(31)

typedef struct gic_v5_its gic_v5_its;

typedef struct gic_v5_its_frame{
	struct gic_v5_its_frame*next;
	gic_v5_its*its;
	uint64_t phys;
}gic_v5_its_frame;

typedef struct gic_v5_its_event{
	struct gic_v5_its_event*next;
	uint32_t event;
	uint32_t lpi;
	unsigned irq;
}gic_v5_its_event;

typedef struct gic_v5_its_device{
	struct gic_v5_its_device*next;
	uint32_t devid;
	void*itt;
	dma_addr_t itt_dma;
	size_t itt_size;
	gic_v5_its_event*events;
}gic_v5_its_device;

struct gic_v5_its{
	device*dev;
	void*base;
	uint64_t phys;
	unsigned device_bits;
	unsigned event_bits;
	uint64_t*devtab;
	dma_addr_t devtab_dma;
	size_t devtab_size;
	gic_v5_its_device*devices;
	gic_v5_its_frame*frames;
	irq_domain*parent;
	spinlock lock;
};

static uint64_t its_lpi_used[(IRQ_COUNT+63)/64];
static spinlock its_lpi_lock=spinlock_initiator;

static int its_wait_idle(gic_v5_its*its){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		if(mmio_read32((uint8_t*)its->base+ITS_STATUSR)&ITS_STATUS_IDLE)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static int its_invalidate_device(gic_v5_its*its,uint32_t devid){
	mmio_write64((uint8_t*)its->base+ITS_DIDR,devid);
	mmio_write32((uint8_t*)its->base+ITS_INV_DEVICER,BIT(31)|(its->event_bits<<1));
	return its_wait_idle(its);
}

static int its_invalidate_event(gic_v5_its*its,uint32_t devid,uint32_t event){
	mmio_write64((uint8_t*)its->base+ITS_DIDR,devid);
	mmio_write32((uint8_t*)its->base+ITS_EIDR,event);
	mmio_write32((uint8_t*)its->base+ITS_INV_EVENTR,BIT(31));
	return its_wait_idle(its);
}

static int its_alloc_lpi(uint32_t*out){
	unsigned bits=gic_v5_irs_lpi_bits();
	unsigned count=bits?MIN(IRQ_COUNT,1U<<bits):0;
	uintn_t flags;
	if(!count)return EPROBE_DEFER;
	flags=spinlock_lock_irqsave(&its_lpi_lock);
	for(unsigned id=0;id<count;id++){
		if(its_lpi_used[id/64]&(1ULL<<(id%64)))continue;
		its_lpi_used[id/64]|=1ULL<<(id%64),*out=id;
		spinlock_unlock_irqrestore(&its_lpi_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&its_lpi_lock,flags);
	return ENOSPC;
}

static void its_free_lpi(uint32_t id){
	uintn_t flags;
	if(id>=IRQ_COUNT)return;
	flags=spinlock_lock_irqsave(&its_lpi_lock);
	its_lpi_used[id/64]&=~(1ULL<<(id%64));
	spinlock_unlock_irqrestore(&its_lpi_lock,flags);
}

static gic_v5_its_device*its_find_device(gic_v5_its*its,uint32_t devid){
	for(gic_v5_its_device*d=its->devices;d;d=d->next)
		if(d->devid==devid)return d;
	return NULL;
}

static gic_v5_its_device*its_alloc_device(gic_v5_its*its,uint32_t devid){
	gic_v5_its_device*dev;
	if(!(dev=zalloc(sizeof(*dev))))return NULL;
	dev->devid=devid;
	dev->itt_size=round_up(((size_t)1U<<its->event_bits)*sizeof(uint64_t),PAGE_SIZE);
	dev->itt=dma_alloc_coherent(its->dev,dev->itt_size,&dev->itt_dma);
	if(!dev->itt){
		free(dev);
		return NULL;
	}
	if(dev->itt_dma&~ITS_DT_BASER_ADDR_MASK){
		dma_free_coherent(its->dev,dev->itt_size,dev->itt,dev->itt_dma);
		free(dev);
		errno=ERANGE;
		return NULL;
	}
	memzero(dev->itt,dev->itt_size);
	return dev;
}

static void its_free_device(gic_v5_its*its,gic_v5_its_device*dev){
	if(!dev)return;
	dma_free_coherent(its->dev,dev->itt_size,dev->itt,dev->itt_dma);
	free(dev);
}

static int its_msi_alloc_event(
	void*data,uint32_t devid,uint32_t event,
	unsigned*irq,uint64_t*address,uint32_t*message
){
	gic_v5_its_frame*frame=data;
	gic_v5_its*its=frame?frame->its:NULL;
	gic_v5_its_device*dev,*candidate=NULL;
	gic_v5_its_event*evt;
	uint32_t lpi;
	unsigned virq;
	uintn_t flags;
	int r;
	if(
		unlikely(
			!its||!irq||!address||!message||
			(its->device_bits<32&&devid>=(1U<<its->device_bits))||
			(its->event_bits<32&&event>=(1U<<its->event_bits))
		)
	)return EINVAL;
	if(!(evt=zalloc(sizeof(*evt))))return ENOMEM;
	if((r=its_alloc_lpi(&lpi))!=0){
		free(evt);
		return r;
	}
	evt->event=event,evt->lpi=lpi,evt->irq=IRQ_SPURIOUS;

retry:
	flags=spinlock_lock_irqsave(&its->lock);
	if(!(dev=its_find_device(its,devid))){
		spinlock_unlock_irqrestore(&its->lock,flags);
		if(!candidate&&(candidate=its_alloc_device(its,devid))==NULL){
			r=errno?:ENOMEM;goto fail_event;
		}
		flags=spinlock_lock_irqsave(&its->lock);
		if(its_find_device(its,devid)){
			spinlock_unlock_irqrestore(&its->lock,flags);goto retry;
		}
		dev=candidate,candidate=NULL;
		its->devtab[devid]=(dev->itt_dma&ITS_DT_BASER_ADDR_MASK)|
			((uint64_t)its->event_bits<<59)|ITS_DT_ENTRY_VALID;
		dma_sync_single_for_device(
			its->dev,its->devtab_dma+devid*8,8,DMA_TO_DEVICE
		);
		if((r=its_invalidate_device(its,devid))!=0){
			its->devtab[devid]=0;
			dma_sync_single_for_device(
				its->dev,its->devtab_dma+devid*8,8,DMA_TO_DEVICE
			);
			spinlock_unlock_irqrestore(&its->lock,flags);
			its_free_device(its,dev);goto fail_event;
		}
		dev->next=its->devices,its->devices=dev;
	}
	for(gic_v5_its_event*i=dev->events;i;i=i->next)if(i->event==event){
		spinlock_unlock_irqrestore(&its->lock,flags);r=EBUSY;goto fail_event;
	}
	((uint64_t*)dev->itt)[event]=(lpi&GICV5_HWIRQ_ID_MASK)|ITS_ITT_ENTRY_VALID;
	dma_sync_single_for_device(
		its->dev,dev->itt_dma+event*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE
	);
	if((r=its_invalidate_event(its,devid,event))!=0){
		((uint64_t*)dev->itt)[event]=0;
		spinlock_unlock_irqrestore(&its->lock,flags);goto fail_event;
	}
	evt->next=dev->events,dev->events=evt;
	spinlock_unlock_irqrestore(&its->lock,flags);
	r=irq_domain_create_mapping(
		its->parent,GICV5_HWIRQ_TYPE_LPI|lpi,IRQ_TYPE_EDGE_RISING,&virq
	);
	if(r){
		flags=spinlock_lock_irqsave(&its->lock);
		for(gic_v5_its_event**at=&dev->events;*at;at=&(*at)->next)
			if(*at==evt){
				*at=evt->next;
				break;
			}
		((uint64_t*)dev->itt)[event]=0;
		dma_sync_single_for_device(its->dev,dev->itt_dma+event*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE);
		(void)its_invalidate_event(its,devid,event);
		spinlock_unlock_irqrestore(&its->lock,flags);goto fail_event;
	}
	evt->irq=virq;
	if(candidate)its_free_device(its,candidate);
	*irq=virq,*address=frame->phys,*message=event;
	return 0;

fail_event:
	if(candidate)its_free_device(its,candidate);
	its_free_lpi(lpi),free(evt);
	return r;
}

static int its_msi_alloc(void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message){
	return its_msi_alloc_event(data,devid,0,irq,address,message);
}

static void its_msi_free(void*data,unsigned irq){
	gic_v5_its_frame*frame=data;
	gic_v5_its*its=frame?frame->its:NULL;
	gic_v5_its_device*dev,**dev_at,*empty=NULL;
	gic_v5_its_event*evt=NULL,**evt_at;
	uintn_t flags;
	if(!its)return;
	flags=spinlock_lock_irqsave(&its->lock);
	for(dev_at=&its->devices;(dev=*dev_at)!=NULL;dev_at=&dev->next)
		for(evt_at=&dev->events;(evt=*evt_at)!=NULL;evt_at=&evt->next)
			if(evt->irq==irq)goto found;
	spinlock_unlock_irqrestore(&its->lock,flags);
	return;

found:
	*evt_at=evt->next;
	((uint64_t*)dev->itt)[evt->event]=0;
	dma_sync_single_for_device(its->dev,dev->itt_dma+evt->event*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE);
	(void)its_invalidate_event(its,dev->devid,evt->event);
	if(!dev->events){
		*dev_at=dev->next,its->devtab[dev->devid]=0;
		dma_sync_single_for_device(
			its->dev,its->devtab_dma+dev->devid*8,8,DMA_TO_DEVICE
		);
		(void)its_invalidate_device(its,dev->devid),empty=dev;
	}
	spinlock_unlock_irqrestore(&its->lock,flags);
	(void)irq_domain_dispose_mapping(irq);
	its_free_lpi(evt->lpi),free(evt);
	if(empty)its_free_device(its,empty);
}

static const struct pci_msi_ops its_msi_ops={
	.alloc=its_msi_alloc,
	.alloc_event=its_msi_alloc_event,
	.free=its_msi_free,
};

static void its_release_tables(gic_v5_its*its){
	if(!its||!its->devtab)return;
	mmio_write32((uint8_t*)its->base+ITS_CR0,0);
	dma_free_coherent(
		its->dev,its->devtab_size,its->devtab,its->devtab_dma
	);
	its->devtab=NULL;
}

static int gicv5_its_probe(device*dev){
	gic_v5_its*its;
	fdt tree;
	int child,parent_node,r,frames=0;
	of_node translate;
	uint64_t base,len;
	uint32_t idr1,idr2,cfgr;
	if(unlikely(!dev||!(its=dev->data)||!dev->res||dev->res->length<0x100))
		return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	parent_node=fdt_parent_offset(tree,dev->of.node);
	while(parent_node>=0){
		its->parent=irq_domain_find(tree,parent_node);
		if(its->parent)break;
		parent_node=fdt_parent_offset(tree,parent_node);
	}
	if(parent_node<0)return EPROBE_DEFER;
	its->dev=dev;
	its->base=(void*)(uintn_t)dev->res->base;
	its->phys=dev->res->real;
	spinlock_init(&its->lock);
	idr1=mmio_read32((uint8_t*)its->base+ITS_IDR1);
	idr2=mmio_read32((uint8_t*)its->base+ITS_IDR2);
	its->device_bits=MIN(idr1&0x3fU,12U);
	its->event_bits=MIN(idr2&0x1fU,12U);
	its->devtab_size=(size_t)1U<<its->device_bits;
	its->devtab_size*=sizeof(uint64_t);
	its->devtab=dma_alloc_coherent(dev,its->devtab_size,&its->devtab_dma);
	if(!its->devtab)return ENOMEM;
	if(its->devtab_dma&~ITS_DT_BASER_ADDR_MASK){
		r=ERANGE;
		goto fail;
	}
	memzero(its->devtab,its->devtab_size);
	dma_sync_single_for_device(
		dev,its->devtab_dma,its->devtab_size,DMA_TO_DEVICE
	);
	mmio_write32((uint8_t*)its->base+ITS_CR0,0);
	if((r=its_wait_idle(its))!=0)goto fail;
	cfgr=its->device_bits&0x3fU;
	mmio_write32((uint8_t*)its->base+ITS_DT_CFGR,cfgr);
	mmio_write64((uint8_t*)its->base+ITS_DT_BASER,its->devtab_dma&ITS_DT_BASER_ADDR_MASK);
	/* Read-allocate for ITT/DT, write-back inner/outer cacheability and
	 * inner-shareable tables, matching Linux's coherent setup. */
	mmio_write32((uint8_t*)its->base+ITS_CR1,BIT(7)|BIT(6)|BIT(4)|BIT(2)|BIT(1)|BIT(0));
	mmio_write32((uint8_t*)its->base+ITS_CR0,ITS_CR0_ENABLE);
	if((r=its_wait_idle(its))!=0)goto fail;
	/* A GICv5 ITS exposes one or more nested translate frames. */
	for(
		child=fdt_first_subnode(tree,dev->of.node);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		gic_v5_its_frame*frame;
		if(!fdt_getprop(tree,child,"msi-controller",NULL))continue;
		translate=(of_node){.fdt=dev->of.fdt,.node=child};
		if(!of_get_reg(&translate,0,&base,&len)||!len)continue;
		if(!(frame=zalloc(sizeof(*frame)))){
			if(!frames){
				r=ENOMEM;
				goto fail;
			}
			dev_notice(dev,"cannot register another ITS translate frame");
			break;
		}
		frame->its=its,frame->phys=base;
		r=pci_msi_controller_register(tree,child,&its_msi_ops,frame);
		if(r){
			free(frame);
			if(!frames)goto fail;
			dev_notice(dev,"cannot register another ITS translate frame");
			break;
		}
		frame->next=its->frames,its->frames=frame,frames++;
	}
	dev_info(dev,"GICv5 ITS: %u DeviceID bits, %u EventID bits, %d frames",its->device_bits,its->event_bits,frames);
	return 0;

fail:
	its_release_tables(its);
	return r;
}

static const char gic_v5_its_name[]="ARM GICv5 ITS";
static const of_match gic_v5_its_of_match[]={
	{"arm,gic-v5-its",gic_v5_its_name},
	{NULL,NULL},
};

static driver gic_v5_its_driver={
	.id="arm-gic-v5-its",
	.name="ARM GICv5 Interrupt Translation Service",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v5_its),
	.probe=gicv5_its_probe,
	.of=(of_match*)gic_v5_its_of_match,
	.features={
		.mmio=true,
		.early=true,
	},
};

REGISTER_DRIVER(gic_v5_its_driver);
