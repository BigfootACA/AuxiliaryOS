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

static int arm_lpae_leaf(arm_lpae_pgtable*table,uint64_t iova,bool create,arm_lpae_page**leaf,unsigned*index,arm_lpae_page**spare){
	arm_lpae_page*page=table->root,*child;
	uint64_t descriptor;
	unsigned at;
	for(unsigned level=table->start_level;level<3U;level++){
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
	*index=arm_lpae_index(iova,3U);
	return 0;
}

static uint64_t arm_lpae_pte(uint64_t paddr,unsigned prot){
	uint64_t pte=(paddr&ARM_LPAE_ADDR_MASK)|ARM_LPAE_VALID|ARM_LPAE_TABLE|ARM_LPAE_AF|ARM_LPAE_SH_ISH;
	pte |= ARM_LPAE_AP_UNPRIV;
	pte|=(prot&IOMMU_CACHE)?ARM_LPAE_ATTR_NORMAL:ARM_LPAE_ATTR_DEVICE;
	if(!(prot&IOMMU_WRITE))pte|=ARM_LPAE_AP_RO;
	if(prot&IOMMU_NOEXEC)pte|=ARM_LPAE_PXN|ARM_LPAE_UXN;
	return pte;
}

int arm_lpae_map(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	arm_lpae_page*leaf,*spare=NULL;
	uint64_t descriptor;
	size_t done=0;
	unsigned index;
	int r=0;
	if(unlikely(
		!table||!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(paddr&(ARM_LPAE_PAGE_SIZE-1U))||
		(size&(ARM_LPAE_PAGE_SIZE-1U))||!(prot&(IOMMU_READ|IOMMU_WRITE))
	))return EINVAL;
	if(iova>UINT64_MAX-(size-1U)||paddr>UINT64_MAX-(size-1U)||!arm_lpae_address_valid(table,iova+size-1U,paddr+size-1U))return ERANGE;
	spinlock_lock(&table->lock);
	for(;done<size;done+=ARM_LPAE_PAGE_SIZE){
		for(;;){
			r=arm_lpae_leaf(table,iova+done,true,&leaf,&index,&spare);
			if(r!=EAGAIN)break;
			spinlock_unlock(&table->lock);
			if(!(spare=arm_lpae_alloc_page(table)))r=ENOMEM;
			spinlock_lock(&table->lock);
			if(r==ENOMEM)break;
		}
		if(r)break;
		descriptor=arm_lpae_pte(paddr+done,prot);
		if(leaf->entries[index]&ARM_LPAE_VALID){
			r=EEXIST;
			break;
		}
		leaf->entries[index]=descriptor;
		dma_sync_single_for_device(
			table->dev,leaf->dma+(dma_addr_t)index*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE
		);
	}
	if(r)while(done){
		done-=ARM_LPAE_PAGE_SIZE;
		if(arm_lpae_leaf(table,iova+done,false,&leaf,&index,NULL)==0){
			leaf->entries[index]=0;
			dma_sync_single_for_device(
				table->dev,leaf->dma+(dma_addr_t)index*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE
			);
		}
	}
	spinlock_unlock(&table->lock);
	arm_lpae_free_page(table,spare);
	return r;
}

size_t arm_lpae_unmap(arm_lpae_pgtable*table,uint64_t iova,size_t size){
	arm_lpae_page*leaf;
	size_t done=0;
	unsigned index;
	if(unlikely(!table||!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(size&(ARM_LPAE_PAGE_SIZE-1U))))return 0;
	spinlock_lock(&table->lock);
	for(;done<size;done+=ARM_LPAE_PAGE_SIZE){
		if(arm_lpae_leaf(table,iova+done,false,&leaf,&index,NULL)!=0)break;
		if(!(leaf->entries[index]&ARM_LPAE_VALID))break;
		leaf->entries[index]=0;
		dma_sync_single_for_device(
			table->dev,leaf->dma+(dma_addr_t)index*sizeof(uint64_t),sizeof(uint64_t),DMA_TO_DEVICE
		);
	}
	spinlock_unlock(&table->lock);
	return done;
}

uint64_t arm_lpae_iova_to_phys(arm_lpae_pgtable*table,uint64_t iova){
	arm_lpae_page*leaf;
	uint64_t descriptor,phys=UINT64_MAX;
	unsigned index;
	if(!table)return UINT64_MAX;
	spinlock_lock(&table->lock);
	if(arm_lpae_leaf(table,iova,false,&leaf,&index,NULL)==0&&((descriptor=leaf->entries[index])&ARM_LPAE_VALID))
		phys=(descriptor&ARM_LPAE_ADDR_MASK)|(iova&(ARM_LPAE_PAGE_SIZE-1U));
	spinlock_unlock(&table->lock);
	return phys;
}
