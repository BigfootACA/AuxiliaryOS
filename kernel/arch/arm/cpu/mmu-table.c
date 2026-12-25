/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7-LPAE page table management
 */

#define TAG "mmu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/page.h>
#include<mmu.h>

static spinlock mmu_tbl_lock=spinlock_initiator;

static mmu_table*table_from_desc(table_desc*desc){
	uintn_t virt;
	if(unlikely(!desc||!desc->valid||desc->type!=TABLE_DESC_TABLE))return NULL;
	virt=mm_phys_to_virt(ADDR_FROM_PAGE(desc->page));
	if(!virt||virt==UINTN_MAX)return NULL;
	return (mmu_table*)virt;
}

table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	uint8_t lvl=MMU_ROOT_LEVEL;
	mmu_table*tbl=root;
	virt_addr_desc va={.address=virt};
	if(level)*level=lvl;
	if(unlikely(!root))return NULL;
	while(lvl<=MMU_LAST_LEVEL){
		uint16_t index;
		table_desc*desc;
		if(!tbl||tbl==(void*)UINTN_MAX)return NULL;
		index=virt_level_index(va,lvl);
		if(index==UINT16_MAX)return NULL;
		desc=&tbl->entry[index];
		if(!desc->valid)return NULL;
		if(desc->type==TABLE_DESC_BLOCK)return desc;
		if(desc->type==TABLE_DESC_BLOCK_L3&&lvl==MMU_LAST_LEVEL)return desc;
		if(!(tbl=table_from_desc(desc)))return NULL;
		lvl++;
		if(level)*level=lvl;
	}
	return NULL;
}

table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){
	uint64_t raw=virt<VIRT_MEMORY_START?arm_read_ttbr0():arm_read_ttbr1();
	uintn_t phys=(uintn_t)(raw&PHY_ADDR_MAX);
	if(virt>=VIRT_MEMORY_START){
		if(phys<2*sizeof(table_desc))return NULL;
		phys-=2*sizeof(table_desc);
	}
	if(!phys)return NULL;
	return mmu_lookup_map_in((void*)mm_phys_to_virt(phys),virt,level);
}

static mmu_table*mmu_alloc_pool_tbl(void){
	mmu_table*ret=NULL;
	size_t i,tbl_cnt=mmu_tbl_size/sizeof(mmu_table);
	size_t tbl_max=sizeof(mmu_tbl_usage)*8;
	spinlock_lock(&mmu_tbl_lock);
	if(tbl_cnt<=tbl_max)for(i=0;i<tbl_cnt;i++){
		if((mmu_tbl_usage>>i)&1)continue;
		mmu_tbl_usage|=BIT(i);
		ret=&(&mmu_tbl)[i];
		break;
	}
	spinlock_unlock(&mmu_tbl_lock);
	return ret;
}

static mmu_table*mmu_alloc_tbl_noreclaim(void){
	page*p;
	mmu_table*ret=NULL;
	bool buddy_ready = mm_page_total_count() > 0;

	if (buddy_ready) {
		p = alloc_pages_flags(0, 0);
		if (p)
			ret = page_to_virt(p);
	}
	if(!ret)ret=mmu_alloc_pool_tbl();
	if (!ret && buddy_ready) {
		p=alloc_pages_flags(0,MM_ALLOC_RESERVE);
		if(p)ret=page_to_virt(p);
	}
	if(!ret)return NULL;
	memzero(ret,PAGE_SIZE);
	return ret;
}

mmu_table*mmu_alloc_tbl(void){
	page*p;
	mmu_table*ret=mmu_alloc_tbl_noreclaim();
	if(ret)return ret;
	/* Root-table callers may reclaim after non-blocking sources are exhausted. */
	if(likely(mm_slab_is_ready())){
		p=alloc_pages_flags(0,MM_ALLOC_RECLAIM|MM_ALLOC_OOM|MM_ALLOC_RESERVE);
		if(p)ret=page_to_virt(p);
	}
	if(unlikely(!ret))EPRET(ENOMEM);
	memzero(ret,PAGE_SIZE);
	return ret;
}

void mmu_free_tbl(mmu_table*tbl){
	mmu_table*pool_end=(void*)&mmu_tbl+mmu_tbl_size;
	if(WARN_ON(((uintn_t)tbl)%PAGE_SIZE!=0))return;
	if(tbl>=&mmu_tbl&&tbl<pool_end){
		ptrdiff_t off=(uintn_t)tbl-(uintn_t)&mmu_tbl;
		size_t index;
		if(WARN_ON(off<0||off%sizeof(mmu_table)!=0))return;
		index=off/sizeof(mmu_table);
		if(WARN_ON(index>=sizeof(mmu_tbl_usage)*8))return;
		spinlock_lock(&mmu_tbl_lock);
		if(!((mmu_tbl_usage>>index)&1)){
			spinlock_unlock(&mmu_tbl_lock);
			WARN_ON(true);
			return;
		}
		mmu_tbl_usage&=~BIT(index);
		spinlock_unlock(&mmu_tbl_lock);
	}else if(likely(mm_heap_is_initialized()))mm_mem_free(tbl);
	else warning("No free mmu table method");
}

static void write_desc(table_desc*item,table_desc next){
	if(item->valid){
		item->value=0;
		arm_clean_data_cache_by_mva((uintn_t)item);
		arm_data_sync_barrier();
		arm_inv_tlb_el1();
	}
	item->value=next.value;
	arm_clean_data_cache_by_mva((uintn_t)item);
	arm_data_sync_barrier();
	arm_ins_sync_barrier();
}

void mmu_free_item_rec(table_desc*dsc,uint8_t level){
	table_desc old;
	mmu_table*next;
	if(!dsc||!dsc->valid)return;
	old.value=dsc->value;
	next=old.type==TABLE_DESC_TABLE&&level<MMU_LAST_LEVEL?
		table_from_desc(&old):NULL;
	write_desc(dsc,(table_desc){.value=0});
	if(next)mmu_free_tbl_rec(next,level+1);
}

static void mmu_free_subtree(table_desc dsc,uint8_t level){
	mmu_table*next;
	if(!dsc.valid||dsc.type!=TABLE_DESC_TABLE||level>=MMU_LAST_LEVEL)return;
	if(!(next=table_from_desc(&dsc)))return;
	mmu_free_tbl_rec(next,level+1);
}

void mmu_free_tbl_rec(mmu_table*tbl,uint8_t level){
	size_t i;
	if(level<MMU_LAST_LEVEL)for(i=0;i<ARRAYLEN(tbl->entry);i++)
		mmu_free_item_rec(&tbl->entry[i],level);
	mmu_free_tbl(tbl);
}

static void mmu_item_fill_block_flags(
	table_desc*item,
	mem_type type,
	memory_map_flags flags
){
	table_desc tmp;
	if(!item)return;
	tmp.value=item->value;
	switch(type){
		case MEM_MMIO:
			tmp.block.mair_index=MAIR_INDEX_DEVICE;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=true;
		break;
		case MEM_KERNEL:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=false;
			tmp.block.priv_noexec=false;
		break;
		case MEM_HEAP:
		case MEM_AVAILABLE:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=true;
		break;
		case MEM_USER:
		case MEM_USER_CODE:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=true;
			tmp.block.not_global=true;
			tmp.block.priv_noexec=true;
			tmp.block.unpriv_noexec=type!=MEM_USER_CODE;
		break;
		case MEM_RESERVED:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=true;
		break;
		case MEM_FIRMWARE:
			tmp.block.mair_index=MAIR_INDEX_NON_CACHE;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=false;
		break;
		default:;
	}
	/* User code that may not be read still has to be reached to be run. */
	if(!flags.bits.readable&&!(tmp.block.not_global&&flags.bits.executable)){
		tmp.block.accessible=false;
		tmp.block.unpriv_access=false;
	}
	if(!flags.bits.executable){
		tmp.block.priv_noexec=true;
		tmp.block.unpriv_noexec=true;
	}
	tmp.block.unwritable=!flags.bits.writable;
	if(flags.bits.write_through)switch(tmp.block.mair_index){
		case MAIR_INDEX_DEFAULT:
		case MAIR_INDEX_WRITE_BACK:
			tmp.block.mair_index=MAIR_INDEX_WRITE_THROUGH;
	}
	if(flags.bits.unbuffered||flags.bits.uncached)switch(tmp.block.mair_index){
		case MAIR_INDEX_DEFAULT:
		case MAIR_INDEX_WRITE_BACK:
		case MAIR_INDEX_WRITE_THROUGH:
			tmp.block.mair_index=MAIR_INDEX_NON_CACHE;
	}
	tmp.block.non_secure=flags.bits.nonsecure;
	tmp.block.shareable=!flags.bits.nonshare;
	tmp.block.shareable_inner=tmp.block.shareable;
	item->value=tmp.value;
}

bool mmu_item_compare_flags(table_desc*item0,table_desc*item1){
	table_desc e0,e1;
	if(unlikely(!item0||!item1))return false;
	e0.value=item0->value,e1.value=item1->value;
	e0.page=0,e1.page=0;
	return e0.value==e1.value;
}

bool mmu_item_compare_block_flags(table_desc*item,mem_type type,memory_map_flags flags){
	table_desc other={.value=0};
	if(unlikely(!item||!item->valid))return false;
	mmu_item_fill_block_flags(&other,type,flags);
	return mmu_item_compare_flags(item,&other);
}

int mmu_item_set_next_tbl(table_desc*item,uint8_t level,mmu_table*next){
	table_desc tmp={.value=0};
	uintn_t phys;
	if(unlikely(!item||!next||level<MMU_ROOT_LEVEL||level>=MMU_LAST_LEVEL))RET(EINVAL);
	phys=mm_virt_to_phys((uintn_t)next);
	if(unlikely(!phys||phys==UINTN_MAX)){
		log_error("cannot resolve mmu table %p to a physical address",next);
		RET(EFAULT);
	}
	tmp.valid=true,tmp.type=TABLE_DESC_TABLE,tmp.page=ADDR_TO_PAGE(phys);
	cache_wb_data(next,sizeof(mmu_table));
	write_desc(item,tmp);
	RET(0);
}

void mmu_item_set_block(
	table_desc*item,
	uint8_t level,
	uint64_t phys,
	table_desc*template
){
	table_desc tmp;
	if(unlikely(!item||!template||level<MMU_ROOT_LEVEL||level>MMU_LAST_LEVEL))return;
	tmp.value=template->value;
	tmp.valid=true;
	tmp.type=level==MMU_LAST_LEVEL?TABLE_DESC_BLOCK_L3:TABLE_DESC_BLOCK;
	tmp.page=ADDR_TO_PAGE(phys);
	write_desc(item,tmp);
}

static int expand_block(table_desc*desc,uint8_t level){
	int r;
	table_desc*item;
	mmu_table*next;
	uint8_t next_level=level+1;
	size_t addend;
	if(unlikely(!desc||level<MMU_ROOT_LEVEL||level>=MMU_LAST_LEVEL))RET(EINVAL);
	if(unlikely(!desc->valid||desc->type!=TABLE_DESC_BLOCK))RET(EBADF);
	if(WARN_WITH(
		!(next=mmu_alloc_tbl_noreclaim()),
		"Alloc mmu table failed"
	))RET(ENOMEM);
	addend=ADDR_TO_PAGE(MMU_BLOCK_SIZE(next_level));
	for(size_t i=0;i<ARRAYLEN(next->entry);i++){
		item=&next->entry[i];
		item->value=desc->value;
		item->page+=addend*i;
		if(next_level==MMU_LAST_LEVEL)item->type=TABLE_DESC_BLOCK_L3;
	}
	if(unlikely((r=mmu_item_set_next_tbl(desc,level,next))!=0)){
		mmu_free_tbl(next);
		return r;
	}
	RET(0);
}

static int map_level(
	mmu_table*table,
	virt_addr_desc*virt,
	uint64_t*phys,
	size_t*len,
	table_desc*template,
	uint8_t level
){
	int r;
	bool update=false;
	mmu_table*next=NULL;
	table_desc*desc,old={.value=0};
	size_t block;
	uint16_t index;
	if(unlikely(!table||!virt||!phys||!len||level>MMU_LAST_LEVEL))RET(EINVAL);
	block=MMU_BLOCK_SIZE(level);
	index=virt_level_index(*virt,level);
	if(unlikely(index>VIRT_LEVEL_INDEX_MAX))RET(ERANGE);
	desc=&table->entry[index];
	if(*len>=block&&virt->address%block==0&&*phys%block==0){
		if(desc->valid&&desc->type==TABLE_DESC_TABLE)
			old.value=desc->value,update=true;
		mmu_item_set_block(desc,level,*phys,template);
		if(update)mmu_free_subtree(old,level);
	 *phys+=block,virt->address+=block,*len-=block;
		RET(0);
	}
	if(level>=MMU_LAST_LEVEL)RET(ERANGE);
	if(desc->valid){
		if(desc->type==TABLE_DESC_BLOCK){
			r=expand_block(desc,level);
			if(unlikely(r!=0))return r;
		}
		if(desc->type==TABLE_DESC_TABLE){
			if(!(next=table_from_desc(desc)))RET(EFAULT);
		}else RET(ENOTSUP);
	}else if(WARN_WITH(
		!(next=mmu_alloc_tbl_noreclaim()),
		"Alloc mmu table failed"
	))RET(ENOMEM);
	else update=true;
	while(*len>0&&virt_level_index(*virt,level)==index){
		r=map_level(next,virt,phys,len,template,level+1);
		if(likely(r==0))continue;
		if(update)mmu_free_tbl_rec(next,level+1);
		return r;
	}
	if(update&&unlikely((r=mmu_item_set_next_tbl(desc,level,next))!=0)){
		mmu_free_tbl_rec(next,level+1);
		return r;
	}
	RET(0);
}

int mmu_map_virt_to_phy(
	mmu_table*table,
	uint64_t virt,
	uint64_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	int r;
	table_desc template={.value=0};
	virt_addr_desc va;
	uint64_t address_space=(uint64_t)UINT32_MAX+1;
	if(unlikely(!table||!len))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	if(unlikely(virt>UINT32_MAX||virt%PAGE_SIZE))RET(EFAULT);
	if(unlikely((uint64_t)len>address_space-virt))RET(ERANGE);
	if(unlikely(phys>PHY_ADDR_MAX||phys%PAGE_SIZE))RET(EFAULT);
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1-phys))RET(ERANGE);
	va.address=(uint32_t)virt;
	mmu_item_fill_block_flags(&template,type,flags);
	while(len>0){
		size_t old_len=len;
		r=map_level(table,&va,&phys,&len,&template,MMU_ROOT_LEVEL);
		if(unlikely(r!=0))return r;
		if(unlikely(len>=old_len))RET(EFAULT);
	}
	RET(0);
}

static int unmap_level(
	mmu_table*table,
	virt_addr_desc*virt,
	size_t*len,
	uint8_t level,
	bool sparse
){
	int r;
	size_t i,block;
	uint16_t index;
	table_desc*desc;
	bool empty=true;
	if(unlikely(!table||!virt||!len||level>MMU_LAST_LEVEL))RET(EINVAL);
	block=MMU_BLOCK_SIZE(level);
	index=virt_level_index(*virt,level);
	if(unlikely(index>VIRT_LEVEL_INDEX_MAX))RET(ERANGE);
	desc=&table->entry[index];
	if(unlikely(!desc->valid)){
		if(!sparse)RET(EFAULT);
		size_t span=MIN(*len,block-(virt->address&(block-1U)));
		*len-=span,virt->address+=span;
		RET(0);
	}
	if(desc->type==TABLE_DESC_TABLE&&level<MMU_LAST_LEVEL){
		mmu_table*next=table_from_desc(desc);
		if(unlikely(!next))RET(EFAULT);
		while(*len>0&&virt_level_index(*virt,level)==index){
			r=unmap_level(next,virt,len,level+1,sparse);
			if(likely(r==0))continue;
			return r;
		}
		for(i=0;i<ARRAYLEN(next->entry);i++)if(next->entry[i].valid){
			empty=false;
			break;
		}
		if(empty)mmu_free_item_rec(desc,level);
		RET(0);
	}
	if((virt->address%block!=0||block>*len)&&level<MMU_LAST_LEVEL){
		r=expand_block(desc,level);
		if(unlikely(r!=0))return r;
		return unmap_level(table,virt,len,level,sparse);
	}
	if(*len<block)RET(EFAULT);
	mmu_free_item_rec(desc,level);
 *len-=block,virt->address+=block;
	RET(0);
}

static int unmap_range(mmu_table*table,uint64_t virt,size_t len,bool sparse){
	int r;
	virt_addr_desc va;
	uint64_t address_space=(uint64_t)UINT32_MAX+1;
	if(unlikely(!table||!len))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	if(unlikely(virt>UINT32_MAX||virt%PAGE_SIZE))RET(EFAULT);
	if(unlikely((uint64_t)len>address_space-virt))RET(ERANGE);
	va.address=(uint32_t)virt;
	while(len>0){
		size_t old_len=len;
		r=unmap_level(table,&va,&len,MMU_ROOT_LEVEL,sparse);
		if(unlikely(r!=0))return r;
		if(unlikely(len>=old_len))RET(EFAULT);
	}
	RET(0);
}

int mmu_unmap_virt(mmu_table*table,uint64_t virt,size_t len){
	return unmap_range(table,virt,len,false);
}

int mmu_unmap_virt_sparse(mmu_table*table,uint64_t virt,size_t len){
	return unmap_range(table,virt,len,true);
}
