#define TAG "arm-smmu-pgtable"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include "arm-smmu-pgtable.h"

static unsigned arm_lpae_index(uint64_t iova,unsigned level){
	return (unsigned)((iova>>(ARM_LPAE_PAGE_SHIFT+9U*(3U-level)))&0x1ffU);
}

static arm_lpae_page*arm_lpae_find_page(arm_lpae_pgtable*table,dma_addr_t dma){
	arm_lpae_page*page;
	dma&=ARM_LPAE_ADDR_MASK;
	for(page=table->pages;page;page=page->next)
		if((page->dma&ARM_LPAE_ADDR_MASK)==dma)return page;
	return NULL;
}

static arm_lpae_page*arm_lpae_alloc_page(arm_lpae_pgtable*table){
	arm_lpae_page*page;
	dma_addr_t dma;
	uint64_t*entries;
	if(unlikely(!(page=zalloc(sizeof(*page)))))return NULL;
	entries=dma_alloc_coherent(table->dev,ARM_LPAE_PAGE_SIZE,&dma);
	if(!entries||dma>table->pa_mask||(dma&(ARM_LPAE_PAGE_SIZE-1U))){
		if(entries)dma_free_coherent(table->dev,ARM_LPAE_PAGE_SIZE,entries,dma);
		free(page);
		return NULL;
	}
	page->entries=entries;
	page->dma=dma;
	return page;
}

static void arm_lpae_free_page(arm_lpae_pgtable*table,arm_lpae_page*page){
	if(!table||!page)return;
	dma_free_coherent(table->dev,ARM_LPAE_PAGE_SIZE,page->entries,page->dma);
	free(page);
}

static void arm_lpae_link_page(arm_lpae_pgtable*table,arm_lpae_page*page){
	page->next=table->pages;
	table->pages=page;
}

int arm_lpae_pgtable_init(arm_lpae_pgtable*table,device*dev,unsigned iova_bits,uint64_t pa_mask){
	if(unlikely(!table||!dev||iova_bits<32U||iova_bits>48U||pa_mask<UINT32_MAX))return EINVAL;
	memset(table,0,sizeof(*table));
	table->dev=dev;
	table->iova_bits=(uint8_t)iova_bits;
	table->pa_mask=pa_mask;
	table->start_level=(uint8_t)(iova_bits>39U?0U:1U);
	spinlock_init(&table->lock);
	if(!(table->root=arm_lpae_alloc_page(table)))return ENOMEM;
	arm_lpae_link_page(table,table->root);
	return 0;
}

void arm_lpae_pgtable_destroy(arm_lpae_pgtable*table){
	arm_lpae_page*page,*next;
	if(!table)return;
	for(page=table->pages;page;page=next){
		next=page->next;
		dma_free_coherent(table->dev,ARM_LPAE_PAGE_SIZE,page->entries,page->dma);
		free(page);
	}
	memset(table,0,sizeof(*table));
}

static bool arm_lpae_address_valid(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr){
	uint64_t iova_mask=table->iova_bits==64U?UINT64_MAX:(BIT(table->iova_bits)-1U);
	return !(iova&~iova_mask)&&!(paddr&~table->pa_mask);
}

static int arm_lpae_leaf(
	arm_lpae_pgtable*table,uint64_t iova,unsigned target,bool create,
	arm_lpae_page**leaf,unsigned*index,arm_lpae_page**spare
){
	arm_lpae_page*page=table->root,*child;
	uint64_t descriptor;
	unsigned at;
	for(unsigned level=table->start_level;level<target;level++){
		at=arm_lpae_index(iova,level);
		descriptor=page->entries[at];
		if(!(descriptor&ARM_LPAE_VALID)){
			if(!create)return ENOENT;
			/* Caller supplies a page allocated while the page-table spinlock was dropped. */
			if(!spare||!(child=*spare))return EAGAIN;
			*spare=NULL;
			arm_lpae_link_page(table,child);
			descriptor=(child->dma&ARM_LPAE_ADDR_MASK)|ARM_LPAE_VALID|ARM_LPAE_TABLE;
			page->entries[at]=descriptor;
			dma_sync_single_for_device(
				table->dev,page->dma+(dma_addr_t)at*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE
			);
		}else{
			if((descriptor&(ARM_LPAE_VALID|ARM_LPAE_TABLE))!=(ARM_LPAE_VALID|ARM_LPAE_TABLE))return EEXIST;
			child=arm_lpae_find_page(table,descriptor&ARM_LPAE_ADDR_MASK);
			if(!child)return EFAULT;
		}
		page=child;
	}
	*leaf=page;
	*index=arm_lpae_index(iova,target);
	return 0;
}

static uint64_t arm_lpae_size(unsigned level){
	return BIT(ARM_LPAE_PAGE_SHIFT+9U*(3U-level));
}

static int arm_lpae_lookup(
	arm_lpae_pgtable*table,uint64_t iova,arm_lpae_page**leaf,unsigned*index,unsigned*level
){
	arm_lpae_page*page=table->root;

	for(*level=table->start_level;*level<=3U;(*level)++){
		uint64_t descriptor;
		*index=arm_lpae_index(iova,*level);
		descriptor=page->entries[*index];
		if(!(descriptor&ARM_LPAE_VALID))return ENOENT;
		if(*level==3U||!(descriptor&ARM_LPAE_TABLE)){
			if(!*level)return EFAULT;
			*leaf=page;
			return 0;
		}
		if(!(page=arm_lpae_find_page(table,descriptor)))return EFAULT;
	}
	return EFAULT;
}

static uint64_t arm_lpae_pte(uint64_t paddr,unsigned prot,unsigned level){
	uint64_t pte=(paddr&ARM_LPAE_ADDR_MASK)|ARM_LPAE_VALID|ARM_LPAE_AF|ARM_LPAE_NG;

	if(level==3U)pte|=ARM_LPAE_TABLE;
	pte|=(prot&IOMMU_CACHE)?ARM_LPAE_SH_ISH:ARM_LPAE_SH_OSH;
	if(!(prot&IOMMU_PRIV))pte|=ARM_LPAE_AP_UNPRIV;
	pte|=(prot&IOMMU_MMIO)?ARM_LPAE_ATTR_DEVICE:
		(prot&IOMMU_CACHE)?ARM_LPAE_ATTR_NORMAL:ARM_LPAE_ATTR_NC;
	if(!(prot&IOMMU_WRITE))pte|=ARM_LPAE_AP_RO;
	if(prot&IOMMU_NOEXEC)pte|=ARM_LPAE_PXN|ARM_LPAE_UXN;
	return pte;
}

static size_t arm_lpae_clear(arm_lpae_pgtable*table,uint64_t iova,size_t size){
	arm_lpae_page*leaf;
	size_t done=0,block,limit,n;
	unsigned index,level;

	while(done<size){
		if(arm_lpae_lookup(table,iova+done,&leaf,&index,&level))break;
		block=arm_lpae_size(level);
		/* Like io-pgtable-arm, retain a block on a partial-block unmap. */
		if((iova+done)%block||size-done<block)break;
		limit=MIN((size-done)/block,ARM_LPAE_ENTRIES-index);
		for(n=0;n<limit;n++){
			uint64_t descriptor=leaf->entries[index+n];

			if(!(descriptor&ARM_LPAE_VALID)||(level<3U&&(descriptor&ARM_LPAE_TABLE)))
				break;
			leaf->entries[index+n]=0;
		}
		if(!n)break;
		dma_sync_single_for_device(
			table->dev,leaf->dma+(dma_addr_t)index*sizeof(uint64_t),
			n*sizeof(uint64_t),DMA_TO_DEVICE
		);
		done+=n*block;
	}
	return done;
}

int arm_lpae_map(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	arm_lpae_page*leaf,*spare=NULL;
	size_t done=0,block,limit,n;
	unsigned index,level;
	int r=0;
	if(unlikely(
		!table||!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(paddr&(ARM_LPAE_PAGE_SIZE-1U))||
		(size&(ARM_LPAE_PAGE_SIZE-1U))||!(prot&(IOMMU_READ|IOMMU_WRITE))
	))return EINVAL;
	if(iova>UINT64_MAX-(size-1U)||paddr>UINT64_MAX-(size-1U)||!arm_lpae_address_valid(table,iova+size-1U,paddr+size-1U))return ERANGE;
	spinlock_lock(&table->lock);
	while(done<size){
		for(level=(prot&IOMMU_PAGE_ONLY)?3U:MAX(1U,table->start_level);level<3U;level++){
			block=arm_lpae_size(level);
			if(size-done>=block&&!((iova+done)%block)&&!((paddr+done)%block))break;
		}
retry_level:
		for(;;){
			r=arm_lpae_leaf(table,iova+done,level,true,&leaf,&index,&spare);
			if(r!=EAGAIN)break;
			spinlock_unlock(&table->lock);
			if(!(spare=arm_lpae_alloc_page(table)))r=ENOMEM;
			spinlock_lock(&table->lock);
			if(r==ENOMEM)break;
		}
		if(r)break;
		if(level<3U&&(leaf->entries[index]&(ARM_LPAE_VALID|ARM_LPAE_TABLE))==
			(ARM_LPAE_VALID|ARM_LPAE_TABLE)){
			level++;
			goto retry_level;
		}
		block=arm_lpae_size(level);
		limit=MIN((size-done)/block,ARM_LPAE_ENTRIES-index);
		for(n=0;n<limit;n++){
			if(leaf->entries[index+n]&ARM_LPAE_VALID)break;
			leaf->entries[index+n]=arm_lpae_pte(paddr+done+n*block,prot,level);
		}
		if(n){
			dma_sync_single_for_device(
				table->dev,leaf->dma+(dma_addr_t)index*sizeof(uint64_t),
				n*sizeof(uint64_t),DMA_TO_DEVICE
			);
		}
		done+=n*block;
		if(n!=limit){
			if(level<3U&&(leaf->entries[index+n]&(ARM_LPAE_VALID|ARM_LPAE_TABLE))==
				(ARM_LPAE_VALID|ARM_LPAE_TABLE))continue;
			r=EEXIST;
			break;
		}
	}
	if(r)(void)arm_lpae_clear(table,iova,done);
	spinlock_unlock(&table->lock);
	arm_lpae_free_page(table,spare);
	return r;
}

size_t arm_lpae_unmap(arm_lpae_pgtable*table,uint64_t iova,size_t size){
	size_t done;
	if(unlikely(!table||!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(size&(ARM_LPAE_PAGE_SIZE-1U))))return 0;
	spinlock_lock(&table->lock);
	done=arm_lpae_clear(table,iova,size);
	spinlock_unlock(&table->lock);
	return done;
}

uint64_t arm_lpae_iova_to_phys(arm_lpae_pgtable*table,uint64_t iova){
	arm_lpae_page*leaf;
	uint64_t descriptor,phys=UINT64_MAX;
	unsigned index,level;
	if(!table)return UINT64_MAX;
	spinlock_lock(&table->lock);
	if(arm_lpae_lookup(table,iova,&leaf,&index,&level)==0){
		descriptor=leaf->entries[index];
		phys=(descriptor&ARM_LPAE_ADDR_MASK)|(iova&(arm_lpae_size(level)-1U));
	}
	spinlock_unlock(&table->lock);
	return phys;
}
