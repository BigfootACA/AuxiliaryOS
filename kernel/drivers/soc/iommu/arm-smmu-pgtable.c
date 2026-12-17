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
#include<platform.h>
#include<kernel/mm/cache.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include "arm-smmu-pgtable.h"

#define ARM_LPAE_CLOSING BIT(31)
#define ARM_LPAE_USERS   (~ARM_LPAE_CLOSING)

static int arm_lpae_rejected(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,
	size_t size,unsigned prot,const char*reason,int error){
	static unsigned reports;
	int saved=errno;
	if(__atomic_fetch_add(&reports,1U,__ATOMIC_RELAXED)<16U)
		log_debug("ARM LPAE rejected: %s table %p state %#x IOVA %#llx PA %#llx size %zu prot %#x errno %d",
			reason,table,table?__atomic_load_n(&table->lifecycle,__ATOMIC_ACQUIRE):0,
			(unsigned long long)iova,(unsigned long long)paddr,size,prot,error);
	errno=saved;
	return error;
}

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
	page->cpu_coherent=dma_is_coherent(table->dev)||
		dma_coherent_is_cpu_coherent(table->dev,entries);
	return page;
}

static void arm_lpae_sync_entries(
	const arm_lpae_page*page,unsigned index,size_t count
){
	if(!count)return;
	if(page->cpu_coherent)mem_barrier();
	else cache_wb_data(&page->entries[index],count*sizeof(uint64_t));
}

static void arm_lpae_free_page(arm_lpae_pgtable*table,arm_lpae_page*page){
	if(!table||!page)return;
	dma_free_coherent(table->dev,ARM_LPAE_PAGE_SIZE,page->entries,page->dma);
	free(page);
}

static void arm_lpae_link_page(arm_lpae_pgtable*table,arm_lpae_page*page){
	table->last_leaf=NULL,table->last_base=UINT64_MAX;
	page->next=table->pages;
	table->pages=page;
}

static bool arm_lpae_get(arm_lpae_pgtable*table){
	uint32_t state=__atomic_load_n(&table->lifecycle,__ATOMIC_ACQUIRE);
	for(;;){
		if(state&ARM_LPAE_CLOSING)return false;
		if(__atomic_compare_exchange_n(&table->lifecycle,&state,state+1U,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return true;
	}
}

static void arm_lpae_put(arm_lpae_pgtable*table){
	uint32_t state=__atomic_sub_fetch(&table->lifecycle,1U,__ATOMIC_ACQ_REL);
	if(!(state&ARM_LPAE_USERS))(void)wait_queue_wake_all(&table->idle);
}

int arm_lpae_pgtable_init_format(
	arm_lpae_pgtable*table,device*dev,unsigned iova_bits,uint64_t pa_mask,
	arm_lpae_format format
){
	if(unlikely(!table||!dev||iova_bits<32U||iova_bits>48U||pa_mask<UINT32_MAX))return EINVAL;
	if(format==ARM_LPAE_FORMAT_ARM_32_LPAE_S1&&
		(iova_bits!=32U||pa_mask>UINT64_C(0xffffffffff)))return EINVAL;
	if(format!=ARM_LPAE_FORMAT_ARM_32_LPAE_S1&&
		format!=ARM_LPAE_FORMAT_AARCH64_S1)return EINVAL;
	memset(table,0,sizeof(*table));
	table->dev=dev;
	table->iova_bits=(uint8_t)iova_bits;
	table->pa_mask=pa_mask;
	table->format=format;
	table->start_level=(uint8_t)(iova_bits>39U?0U:1U);
	spinlock_init(&table->lock);
	table->idle=wait_queue_initiator("arm-lpae-users");
	if(!(table->root=arm_lpae_alloc_page(table)))return ENOMEM;
	arm_lpae_link_page(table,table->root);
	return 0;
}

int arm_lpae_pgtable_init(
	arm_lpae_pgtable*table,device*dev,unsigned iova_bits,uint64_t pa_mask
){
	return arm_lpae_pgtable_init_format(
		table,dev,iova_bits,pa_mask,ARM_LPAE_FORMAT_AARCH64_S1
	);
}

void arm_lpae_pgtable_destroy(arm_lpae_pgtable*table){
	arm_lpae_page*page,*next;
	if(!table)return;
	if(__atomic_fetch_or(&table->lifecycle,ARM_LPAE_CLOSING,__ATOMIC_ACQ_REL)&ARM_LPAE_CLOSING)return;
	(void)wait_event(&table->idle,
		!(__atomic_load_n(&table->lifecycle,__ATOMIC_ACQUIRE)&ARM_LPAE_USERS));
	for(page=table->pages;page;page=next){
		next=page->next;
		arm_lpae_free_page(table,page);
	}
	table->root=NULL,table->pages=NULL,table->dev=NULL;
	table->last_leaf=NULL,table->last_base=UINT64_MAX;
}

static bool arm_lpae_address_valid(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr){
	uint64_t iova_mask=table->iova_bits==64U?UINT64_MAX:(BIT(table->iova_bits)-1U);
	return !(iova&~iova_mask)&&!(paddr&~table->pa_mask);
}

static uint64_t arm_lpae_leaf_base(uint64_t iova){
	return iova&~(uint64_t)(ARM_LPAE_PAGE_SIZE*ARM_LPAE_ENTRIES-1U);
}

static arm_lpae_page*arm_lpae_cached_leaf(arm_lpae_pgtable*table,uint64_t iova){
	return table->last_base==arm_lpae_leaf_base(iova)?table->last_leaf:NULL;
}

static void arm_lpae_cache_leaf(arm_lpae_pgtable*table,uint64_t iova,arm_lpae_page*page){
	/* Parent table descriptors stay linked until the whole table is destroyed. */
	table->last_leaf=page;
	table->last_base=arm_lpae_leaf_base(iova);
}

static int arm_lpae_leaf(
	arm_lpae_pgtable*table,uint64_t iova,unsigned target,bool create,
	arm_lpae_page**leaf,unsigned*index,arm_lpae_page**spare
){
	arm_lpae_page*page=table->root,*child;
	uint64_t descriptor;
	unsigned at;
	if(target==3U&&(child=arm_lpae_cached_leaf(table,iova))){
		*leaf=child;
		*index=arm_lpae_index(iova,3U);
		return 0;
	}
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
			arm_lpae_sync_entries(page,at,1U);
		}else{
			if((descriptor&(ARM_LPAE_VALID|ARM_LPAE_TABLE))!=(ARM_LPAE_VALID|ARM_LPAE_TABLE))return EEXIST;
			child=arm_lpae_find_page(table,descriptor&ARM_LPAE_ADDR_MASK);
			if(!child)return EFAULT;
		}
		page=child;
	}
	*leaf=page;
	*index=arm_lpae_index(iova,target);
	if(target==3U)arm_lpae_cache_leaf(table,iova,page);
	return 0;
}

static uint64_t arm_lpae_size(unsigned level){
	return BIT(ARM_LPAE_PAGE_SHIFT+9U*(3U-level));
}

static int arm_lpae_lookup(
	arm_lpae_pgtable*table,uint64_t iova,arm_lpae_page**leaf,unsigned*index,unsigned*level
){
	arm_lpae_page*page=arm_lpae_cached_leaf(table,iova);
	if(page){
		*leaf=page;
		*index=arm_lpae_index(iova,3U);
		*level=3U;
		return page->entries[*index]&ARM_LPAE_VALID?0:ENOENT;
	}
	page=table->root;

	for(*level=table->start_level;*level<=3U;(*level)++){
		uint64_t descriptor;
		*index=arm_lpae_index(iova,*level);
		descriptor=page->entries[*index];
		if(*level==3U)arm_lpae_cache_leaf(table,iova,page);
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

static uint64_t arm_lpae_pte(
	const arm_lpae_pgtable*table,uint64_t paddr,unsigned prot,unsigned level
){
	uint64_t pte=(paddr&ARM_LPAE_ADDR_MASK)|ARM_LPAE_VALID|ARM_LPAE_AF|ARM_LPAE_NG;

	if(level==3U)pte|=ARM_LPAE_TABLE;
	pte|=(prot&IOMMU_CACHE)?ARM_LPAE_SH_ISH:ARM_LPAE_SH_OSH;
	if(!(prot&IOMMU_PRIV))pte|=ARM_LPAE_AP_UNPRIV;
	if(table->format==ARM_LPAE_FORMAT_ARM_32_LPAE_S1)
		pte|=((prot&IOMMU_MMIO)?2U:(prot&IOMMU_CACHE)?1U:
			(prot&IOMMU_SYS_CACHE)?3U:0U)<<2;
	else pte|=(prot&IOMMU_MMIO)?ARM_LPAE_ATTR_DEVICE:
		(prot&IOMMU_CACHE)?ARM_LPAE_ATTR_NORMAL:
		(prot&IOMMU_SYS_CACHE)?ARM_LPAE_ATTR_SYS_CACHE:ARM_LPAE_ATTR_NC;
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
		arm_lpae_sync_entries(leaf,index,n);
		done+=n*block;
		table->last_leaf=NULL,table->last_base=UINT64_MAX;
	}
	return done;
}

int arm_lpae_map(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	arm_lpae_page*leaf,*spare=NULL;
	size_t done=0,block,limit,n;
	unsigned index,level;
	const char*reason="parent walk";
	int r=0;
	if(unlikely(!table||!arm_lpae_get(table)))
		return arm_lpae_rejected(table,iova,paddr,size,prot,"map lifecycle",EINVAL);
	if(unlikely(
		!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(paddr&(ARM_LPAE_PAGE_SIZE-1U))||
		(size&(ARM_LPAE_PAGE_SIZE-1U))||!(prot&(IOMMU_READ|IOMMU_WRITE))
	)){
		arm_lpae_rejected(table,iova,paddr,size,prot,"alignment/permissions",EINVAL);
		arm_lpae_put(table);return EINVAL;
	}
	if(iova>UINT64_MAX-(size-1U)||paddr>UINT64_MAX-(size-1U)||
		!arm_lpae_address_valid(table,iova+size-1U,paddr+size-1U)){
		arm_lpae_rejected(table,iova,paddr,size,prot,"address range",ERANGE);
		arm_lpae_put(table);
		return ERANGE;
	}
	spinlock_lock(&table->lock);
	if(!table->root){reason="missing root";r=EINVAL;goto unlock;}
	while(done<size){
		for(level=(prot&IOMMU_PAGE_ONLY)||
			table->format==ARM_LPAE_FORMAT_ARM_32_LPAE_S1?
			3U:MAX(1U,table->start_level);level<3U;level++){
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
			if(r==ENOMEM){reason="table allocation";break;}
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
			leaf->entries[index+n]=arm_lpae_pte(
				table,paddr+done+n*block,prot,level
			);
		}
		if(n){
			if(level<3U)table->last_leaf=NULL,table->last_base=UINT64_MAX;
			arm_lpae_sync_entries(leaf,index,n);
		}
		done+=n*block;
		if(n!=limit){
			if(level<3U&&(leaf->entries[index+n]&(ARM_LPAE_VALID|ARM_LPAE_TABLE))==
				(ARM_LPAE_VALID|ARM_LPAE_TABLE))continue;
			reason="occupied PTE";r=EEXIST;
			break;
		}
	}
	if(r)(void)arm_lpae_clear(table,iova,done);
	unlock:
	spinlock_unlock(&table->lock);
	arm_lpae_free_page(table,spare);
	if(r)arm_lpae_rejected(table,iova,paddr,size,prot,reason,r);
	arm_lpae_put(table);
	return r;
}

int arm_lpae_remap(
	arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,
	unsigned old_prot,unsigned new_prot
){
	arm_lpae_page*leaf;
	uint64_t expected,replacement;
	unsigned index,level;
	int r=0;
	if(unlikely(!table||!arm_lpae_get(table)))
		return arm_lpae_rejected(table,iova,paddr,size,new_prot,
			"remap lifecycle",EINVAL);
	if(unlikely(size!=ARM_LPAE_PAGE_SIZE||
		(iova&(ARM_LPAE_PAGE_SIZE-1U))||(paddr&(ARM_LPAE_PAGE_SIZE-1U))||
		!(old_prot&(IOMMU_READ|IOMMU_WRITE))||
		!(new_prot&(IOMMU_READ|IOMMU_WRITE)))){
		r=arm_lpae_rejected(table,iova,paddr,size,new_prot,
			"remap alignment/permissions",EINVAL);
		goto out;
	}
	spinlock_lock(&table->lock);
	r=table->root?arm_lpae_lookup(table,iova,&leaf,&index,&level):ENOENT;
	if(r){
		spinlock_unlock(&table->lock);
		r=arm_lpae_rejected(table,iova,paddr,size,new_prot,
			"remap lookup",r);
		goto out;
	}
	expected=arm_lpae_pte(table,paddr,old_prot,level);
	if(level!=3U||!(leaf->entries[index]&ARM_LPAE_VALID)||
		!(leaf->entries[index]&ARM_LPAE_TABLE)||
		leaf->entries[index]!=expected){
		spinlock_unlock(&table->lock);
		r=arm_lpae_rejected(table,iova,paddr,size,new_prot,
			"remap live entry mismatch",EINVAL);
		goto out;
	}
	replacement=arm_lpae_pte(table,paddr,new_prot,level);
	leaf->entries[index]=replacement;
	dma_sync_single_for_device(table->dev,
		leaf->dma+(dma_addr_t)index*sizeof(uint64_t),
		sizeof(uint64_t),DMA_TO_DEVICE);
	table->last_leaf=NULL,table->last_base=UINT64_MAX;
	spinlock_unlock(&table->lock);
out:
	arm_lpae_put(table);
	return r;
}

size_t arm_lpae_unmap(arm_lpae_pgtable*table,uint64_t iova,size_t size){
	size_t done;
	if(unlikely(!table||!arm_lpae_get(table)))return 0;
	if(unlikely(!size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||(size&(ARM_LPAE_PAGE_SIZE-1U)))){
		arm_lpae_put(table);
		return 0;
	}
	spinlock_lock(&table->lock);
	done=table->root?arm_lpae_clear(table,iova,size):0;
	spinlock_unlock(&table->lock);
	arm_lpae_put(table);
	return done;
}

uint64_t arm_lpae_iova_to_phys(arm_lpae_pgtable*table,uint64_t iova){
	arm_lpae_page*leaf;
	uint64_t descriptor,phys=UINT64_MAX;
	unsigned index,level;
	int r=EINVAL;
	if(!table||!arm_lpae_get(table)){
		arm_lpae_rejected(table,iova,0,0,0,"lookup lifecycle",EINVAL);
		return UINT64_MAX;
	}
	spinlock_lock(&table->lock);
	if(table->root&&!(r=arm_lpae_lookup(table,iova,&leaf,&index,&level))){
		descriptor=leaf->entries[index];
		phys=(descriptor&ARM_LPAE_ADDR_MASK)|(iova&(arm_lpae_size(level)-1U));
	}
	spinlock_unlock(&table->lock);
	if(r&&r!=ENOENT)arm_lpae_rejected(table,iova,0,0,0,"lookup root/walk",r);
	arm_lpae_put(table);
	return phys;
}

int arm_lpae_mapping_matches(arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	arm_lpae_page*leaf;
	uint64_t at,base,block,expected;
	unsigned index,level;
	int r=0;
	/* The same arguments arm_lpae_map would refuse never match. */
	if(!table||!size||((iova|paddr|size)&(ARM_LPAE_PAGE_SIZE-1U)))return EINVAL;
	if(!(prot&(IOMMU_READ|IOMMU_WRITE)))return EINVAL;
	if(iova>UINT64_MAX-(size-1U)||paddr>UINT64_MAX-(size-1U))return ERANGE;
	if(!arm_lpae_address_valid(table,iova+size-1U,paddr+size-1U))return ERANGE;
	if(!arm_lpae_get(table))return EINVAL;
	spinlock_lock(&table->lock);
	for(at=iova;at-iova<size;at=base+block){
		if(!table->root){
			r=ENOENT;
			break;
		}
		r=arm_lpae_lookup(table,at,&leaf,&index,&level);
		if(r)break;
		block=arm_lpae_size(level);
		base=at&~(block-1U);
		expected=arm_lpae_pte(table,paddr+(base-iova),prot,level);
		if(leaf->entries[index]!=expected){
			r=EEXIST;
			break;
		}
		if(base>UINT64_MAX-block)break;
	}
	spinlock_unlock(&table->lock);
	arm_lpae_put(table);
	return r;
}

size_t arm_lpae_unmapped_span(arm_lpae_pgtable*table,uint64_t iova,size_t max_size){
	size_t done=0;
	if(!table||!max_size||(iova&(ARM_LPAE_PAGE_SIZE-1U))||!arm_lpae_get(table))
		return 0;
	max_size=round_down(max_size,ARM_LPAE_PAGE_SIZE);
	spinlock_lock(&table->lock);
	if(!table->root)goto out;
	while(done<max_size){
		uint64_t at=iova+done;
		arm_lpae_page*page=table->root;
		bool mapped=false;
		for(unsigned level=table->start_level;level<=3U;level++){
			unsigned index=arm_lpae_index(at,level);
			uint64_t descriptor=page->entries[index];
			if(!(descriptor&ARM_LPAE_VALID)){
				if(level==3U){
					while(index<ARM_LPAE_ENTRIES&&done<max_size&&
						!(page->entries[index]&ARM_LPAE_VALID)){
						done+=ARM_LPAE_PAGE_SIZE;
						index++;
					}
				}else{
					uint64_t block=arm_lpae_size(level);
					uint64_t step=block-(at&(block-1U));
					size_t rem=max_size-done;
					done+=step<rem?(size_t)step:rem;
				}
				break;
			}
			if(level==3U||!(descriptor&ARM_LPAE_TABLE)){
				mapped=true;
				break;
			}
			page=arm_lpae_find_page(table,descriptor);
			if(!page){
				mapped=true;
				break;
			}
		}
		if(mapped)break;
	}
out:
	spinlock_unlock(&table->lock);
	arm_lpae_put(table);
	return done;
}
