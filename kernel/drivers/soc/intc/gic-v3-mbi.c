/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * GICv3 message based interrupts, adapted from Linux irq-gic-v3-mbi.c.
 */

#define TAG "gic-v3-mbi"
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
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include"gic-common.h"
#include"gic-v3.h"

typedef struct mbi_range{
	uint32_t first;
	uint32_t count;
	uint64_t*used;
}mbi_range;

typedef struct gic_mbi{
	device*dev;
	irq_domain*parent;
	uint64_t phys;
	mbi_range*ranges;
	unsigned range_count;
	spinlock lock;
}gic_mbi;

#if defined(__aarch64__)

static int mbi_alloc(
	void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message
){
	gic_mbi*mbi=data;
	uintn_t flags;
	(void)devid;
	if(unlikely(!mbi||!irq||!address||!message))return EINVAL;
	flags=spinlock_lock_irqsave(&mbi->lock);
	for(unsigned n=0;n<mbi->range_count;n++){
		mbi_range*range=&mbi->ranges[n];
		for(unsigned i=0;i<range->count;i++){
			uint64_t mask=1ULL<<(i%64);
			unsigned virq;
			if(range->used[i/64]&mask)continue;
			virq=irq_find_mapping(mbi->parent,range->first+i);
			if(virq==IRQ_SPURIOUS)continue;
			range->used[i/64]|=mask;
			spinlock_unlock_irqrestore(&mbi->lock,flags);
			if(irq_set_type(virq,IRQ_TYPE_EDGE_RISING)!=0){
				flags=spinlock_lock_irqsave(&mbi->lock);
				range->used[i/64]&=~mask;
				spinlock_unlock_irqrestore(&mbi->lock,flags);
				return EIO;
			}
			*irq=virq,*address=mbi->phys+GICD_SETSPI_NSR;
			*message=range->first+i;
			return 0;
		}
	}
	spinlock_unlock_irqrestore(&mbi->lock,flags);
	return ENOSPC;
}

static void mbi_free(void*data,unsigned irq){
	gic_mbi*mbi=data;
	irq_data*irqd=irq_get_data(irq);
	uintn_t flags;
	if(!mbi||!irqd||irqd->domain!=mbi->parent)return;
	flags=spinlock_lock_irqsave(&mbi->lock);
	for(unsigned n=0;n<mbi->range_count;n++){
		mbi_range*range=&mbi->ranges[n];
		if(irqd->hwirq<range->first||irqd->hwirq-range->first>=range->count)
			continue;
		unsigned i=(unsigned)irqd->hwirq-range->first;
		range->used[i/64]&=~(1ULL<<(i%64));
		break;
	}
	spinlock_unlock_irqrestore(&mbi->lock,flags);
}

static const struct pci_msi_ops mbi_ops={.alloc=mbi_alloc,.free=mbi_free};

static void mbi_release(gic_mbi*mbi){
	if(!mbi)return;
	if(mbi->ranges)for(unsigned i=0;i<mbi->range_count;i++)
		free(mbi->ranges[i].used);
	free(mbi->ranges),free(mbi);
}

int gic_v3_mbi_init(device*dev,irq_domain*parent){
	gic_mbi*mbi;
	fdt tree;
	int cells,r;
	uint64_t alias;
	uint32_t first,count;
	bool overlaps;
	if(unlikely(!dev||!parent))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	if(!tree||!fdt_getprop(tree,dev->of.node,"msi-controller",NULL))return 0;
	cells=of_count_u32(&dev->of,"mbi-ranges");
	if(cells<=0||cells%2)return EINVAL;
	if(unlikely(!(mbi=zalloc(sizeof(*mbi)))))return ENOMEM;
	mbi->dev=dev,mbi->parent=parent,mbi->range_count=(unsigned)cells/2;
	mbi->phys=dev->res?dev->res->real:0;
	if(of_read_u64(&dev->of,"mbi-alias",&alias)==0)mbi->phys=alias;
	spinlock_init(&mbi->lock);
	mbi->ranges=zalloc(mbi->range_count*sizeof(*mbi->ranges));
	if(unlikely(!mbi->ranges)){
		mbi_release(mbi);
		return ENOMEM;
	}
	for(unsigned i=0;i<mbi->range_count;i++){
		mbi_range*range=&mbi->ranges[i];
		if(of_read_u32_index(&dev->of,"mbi-ranges",i*2,&first)<0){
			mbi_release(mbi);
			return EINVAL;
		}
		if(of_read_u32_index(&dev->of,"mbi-ranges",i*2+1,&count)<0){
			mbi_release(mbi);
			return EINVAL;
		}
		if(first<IRQ_SPI_BASE||!count||first>=parent->hwirq_max||count>parent->hwirq_max-first){
			mbi_release(mbi);
			return EINVAL;
		}
		for(unsigned n=0;n<i;n++){
			overlaps=first<mbi->ranges[n].first+mbi->ranges[n].count&&mbi->ranges[n].first<first+count;
			if(!overlaps)continue;
			mbi_release(mbi);
			return EINVAL;
		}
		range->first=first,range->count=count;
		range->used=zalloc(((range->count+63)/64)*sizeof(*range->used));
		if(unlikely(!range->used)){
			mbi_release(mbi);
			return ENOMEM;
		}
		dev_info(dev,"MBI range %u-%u",range->first,range->first+range->count-1);
	}
	r=pci_msi_controller_register(tree,dev->of.node,&mbi_ops,mbi);
	if(r){
		mbi_release(mbi);
		return r;
	}
	dev_info(dev,"GIC MBI frame at 0x%"FMT_H64,mbi->phys);
	return 0;
}
#else
int gic_v3_mbi_init(device*dev,irq_domain*parent){
	(void)dev,(void)parent;
	return 0;
}
#endif
