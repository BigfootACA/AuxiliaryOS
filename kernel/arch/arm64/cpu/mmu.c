/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 MMU Initialize
 *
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
#include<readable.h>
#include<kernel/log.h>
#include<kernel/cache.h>
#include<kernel/spinlock.h>
#include<kernel/memory.h>
#include<kernel/kernel.h>
#include<kernel/page.h>
#include<kernel/sections.h>
#include<mmu.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>
#include<reference/mair.h>
#include<reference/sctlr.h>
#include<reference/id_aa64mmfr0.h>

mmu_table*mmu_linear_table=NULL;
mmu_table*mmu_virtual_table=NULL;
tcr_data arm64_default_tcr;
mair_data arm64_default_mair;

// guards the static mmu_tbl pool bitmap, which several cpus can allocate from
static spinlock mmu_tbl_lock=spinlock_initiator;

static tcr_data setup_tcr(uintn_t bits){
	tcr_data tcr;
	tcr.value=0;
	tcr.r.l.TG0=TCR_TG0_4KB,tcr.r.l.T0SZ=64-bits;
	tcr.r.l.TG1=TCR_TG1_4KB,tcr.r.l.T1SZ=64-bits;
	tcr.r.h.IPS=bit_to_tcr_ps(bits);
	PANIC_IF(
		tcr.r.h.IPS==TCR_PS_UNKNOWN,
		"Address range (%"FMT_UN" bits) too big for configure MMU",bits
	);
	tcr.r.l.SH0=TCR_SH_INNER_SHARE,tcr.r.l.SH1=TCR_SH_INNER_SHARE;
	tcr.r.l.IRGN0=TCR_RGN_WB_WA_CACHE,tcr.r.l.IRGN1=TCR_RGN_WB_WA_CACHE;
	tcr.r.l.ORGN0=TCR_RGN_WB_WA_CACHE,tcr.r.l.ORGN1=TCR_RGN_WB_WA_CACHE;
	return tcr;
}

static mair_data setup_mair(void){
	mair_data mair;
	mair.value=0;

	// device
	mair.entry[MAIR_INDEX_DEVICE].device=MAIR_ATTR_DEVICE_nGnRnE;

	// non cacheable
	mair.entry[MAIR_INDEX_NON_CACHE].inner_non_cache=true;
	mair.entry[MAIR_INDEX_NON_CACHE].outer_non_cache=true;

	// write through
	mair.entry[MAIR_INDEX_WRITE_THROUGH].inner_read_alloc=true;
	mair.entry[MAIR_INDEX_WRITE_THROUGH].outer_read_alloc=true;
	mair.entry[MAIR_INDEX_WRITE_THROUGH].inner_write_alloc=true;
	mair.entry[MAIR_INDEX_WRITE_THROUGH].outer_write_alloc=true;
	mair.entry[MAIR_INDEX_WRITE_THROUGH].inner_non_transient=true;
	mair.entry[MAIR_INDEX_WRITE_THROUGH].outer_non_transient=true;

	// write back
	mair.entry[MAIR_INDEX_WRITE_BACK].value=mair.entry[MAIR_INDEX_WRITE_THROUGH].value;
	mair.entry[MAIR_INDEX_WRITE_BACK].inner_write_back=true;
	mair.entry[MAIR_INDEX_WRITE_BACK].outer_write_back=true;

	// default = write back
	mair.entry[MAIR_INDEX_DEFAULT].value=mair.entry[MAIR_INDEX_WRITE_BACK].value;
	return mair;
}

void mm_mmu_update(memory_map*item){
	int r;
	uintn_t virt;
	if(unlikely(!item))return;
	virt=mm_map_kernel_phy_block(item->base,item->size,item->type,item->flags);
	if(virt==0)log_error("map 0x%"FMT_HN" failed: %s",item->base,strerr);
	virt=mm_phys_to_virt((uintn_t)mmu_linear_table);
	if(virt==UINTN_MAX)return;
	if((r=mmu_map_virt_to_phy(
		(mmu_table*)virt,item->base,item->base,
		item->size,item->type,item->flags
	))!=0)log_error(
		"map linear 0x%"FMT_HN" failed: %s",
		item->base,strerror(r)
	);
}

void mm_mmu_init(void){
	char buff[32];
	size_t id,cnt=0;
	memory_map item;
	uintn_t bits=arm_get_phy_addr_bits();
	log_debug(
		"cpu physical address %"FMT_UN" bits (%s)",
		bits,readable_int(buff,1ULL<<bits)
	);
	for(id=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,id);id++){
		mm_mmu_update(&item);
		cnt++;
	}
	PANIC_IF((cnt<=0),"No any MMU entry updated");
	log_debug("updated %"FMT_S" entires",cnt);
}

/*
 * Walk an explicit root. mmu_lookup_map() is the same thing against whatever
 * TTBR the address selects, but a user address space has to be walked before
 * it is ever installed, and from a cpu running a different one.
 */
table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	uint8_t lvl=0;
	mmu_table*tbl=root;
	virt_addr_desc va={.address=virt};
	if(level)*level=0;
	if(unlikely(!root))return NULL;
	while(lvl<=3){
		if(!tbl||tbl==(void*)UINTN_MAX)return NULL;
		uint16_t index=virt_level_index(va,lvl);
		if(index==UINT16_MAX)return NULL;
		table_desc*desc=&tbl->entry[index];
		if(!desc->valid)return NULL;
		if(desc->type==TABLE_DESC_BLOCK)return desc;
		if(desc->type==TABLE_DESC_BLOCK_L3&&lvl==3)return desc;
		tbl=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc->page));
		lvl++;
		if(level)*level=lvl;
	}
	return NULL;
}

table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){
	virt_addr_desc va={.address=virt};
	ttbr_data ttbr=arm_read_ttbr_el1(va.ttbr_sel);
	if(level)*level=0;
	if(!ttbr.pointer)return NULL;
	/*
	 * BADDR is bits 47:1 of the register, so the table address is
	 * BADDR<<1. Using the raw value only worked while CnP and ASID were
	 * both zero, and would walk garbage the moment a user process gets an
	 * ASID in TTBR0.
	 */
	return mmu_lookup_map_in(
		(void*)mm_phys_to_virt(((uintn_t)ttbr.BADDR)<<1),
		virt,level
	);
}

static mmu_table*mmu_alloc_pool_tbl(void){
	mmu_table*ret=NULL;
	size_t i,tbl_cnt,tbl_max;
	tbl_cnt=mmu_tbl_size/sizeof(mmu_table);
	tbl_max=(sizeof(mmu_tbl_usage)<<3);
	// several cpus can build page tables at once, the bitmap needs a lock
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
	/*
	 * Before the buddy allocator exists, the image-backed pool is the only
	 * possible source. At runtime, use a non-reclaiming buddy fast path first:
	 * mapping callers can hold mm->lock, so reclaim would be unsafe here. Keep
	 * the image-backed tables as an emergency pool for low-memory progress.
	 */
	if(likely(mm_slab_is_ready())&&(p=alloc_pages_flags(0,0)))
		ret=page_to_virt(p);
	if(!ret)ret=mmu_alloc_pool_tbl();
	if(!ret&&likely(mm_slab_is_ready())&&
	   (p=alloc_pages_flags(0,MM_ALLOC_RESERVE)))ret=page_to_virt(p);
	if(!ret)return NULL;
	memzero(ret,PAGE_SIZE);
	return ret;
}

mmu_table*mmu_alloc_tbl(void){
	page*p;
	mmu_table*ret=mmu_alloc_tbl_noreclaim();
	if(ret)return ret;
	/*
	 * Root-table callers do not hold an address-space lock. They may reclaim
	 * after all non-blocking sources have been exhausted.
	 */
	if(likely(mm_slab_is_ready())&&
	   (p=alloc_pages_flags(
		0,MM_ALLOC_RECLAIM|MM_ALLOC_OOM|MM_ALLOC_RESERVE
	   )))
		ret=page_to_virt(p);
	if(unlikely(!ret))EPRET(ENOMEM);
	memzero(ret,PAGE_SIZE);
	return ret;
}

void mmu_free_tbl(mmu_table*tbl){
	if(WARN_ON(((uintn_t)tbl)%PAGE_SIZE!=0))return;
	mmu_table*mmu_tbl_end=(void*)&mmu_tbl+mmu_tbl_size;
	if(tbl>=&mmu_tbl&&tbl<mmu_tbl_end){
		ptrdiff_t off=(uintn_t)tbl-(uintn_t)&mmu_tbl;
		if(WARN_ON(off<0||off%sizeof(mmu_table)!=0))return;
		size_t index=off/sizeof(mmu_table);
		if(WARN_ON(index>=(sizeof(mmu_tbl_usage)<<3)))return;
		spinlock_lock(&mmu_tbl_lock);
		if(!((mmu_tbl_usage>>index)&1)){
			spinlock_unlock(&mmu_tbl_lock);
			WARN_ON(true);
			return;
		}
		mmu_tbl_usage&=~BIT(index);
		spinlock_unlock(&mmu_tbl_lock);
	}else if(likely(mm_heap_is_initialized())){
		mm_mem_free(tbl);
	}else warning("No free mmu table method");
}

/*
 * Zero a live descriptor and release whatever it pointed at.
 *
 * dsc has to point at the descriptor inside its page table: the cache and
 * TLB maintenance below operates on that address. Passing a stack copy would
 * make dc cvac clean an unrelated line of the caller's frame.
 */
void mmu_free_item_rec(table_desc*dsc,uint8_t level){
	table_desc old;
	mmu_table*next_tbl;
	if(!dsc||!dsc->valid)return;
	old.value=dsc->value;
	next_tbl=old.type==TABLE_DESC_TABLE&&level<3?
		(void*)mm_phys_to_virt(ADDR_FROM_PAGE(old.page)):NULL;
	if(next_tbl==(void*)UINTN_MAX)next_tbl=NULL;
	/*
	 * Break the hardware walk before returning a child table to the page
	 * allocator. Otherwise another CPU can follow the still-valid parent
	 * descriptor after the child page has already been reused.
	 */
	dsc->value=0;
	mem_barrier();
	/*
	 * dc ivac would discard the store we just made instead of pushing it
	 * out, leaving the stale descriptor in memory for the table walker.  The
	 * helper also completes the cache maintenance before the broadcast TLB
	 * invalidation can make another cpu walk this descriptor.
	 */
	cache_wb_data(dsc,sizeof(*dsc));
	arm_inv_tlb_el1();
	if(next_tbl)mmu_free_tbl_rec(next_tbl,level+1);
}

// release the subtree hanging off a descriptor we no longer own a slot for
static void mmu_free_subtree(table_desc dsc,uint8_t level){
	mmu_table*next_tbl;
	if(!dsc.valid||dsc.type!=TABLE_DESC_TABLE||level>=3)return;
	next_tbl=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(dsc.page));
	if(!next_tbl||next_tbl==(void*)UINTN_MAX)return;
	mmu_free_tbl_rec(next_tbl,level+1);
}

void mmu_free_tbl_rec(mmu_table*tbl,uint8_t level){
	size_t i;
	/*
	 * The entries of a level N table are level N descriptors.
	 * Passing level+1 here made the recursion skip a level and leak every
	 * level 3 table below a level 2 one.
	 */
	if(level<3)for(i=0;i<ARRAYLEN(tbl->entry);i++)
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
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=false;
		break;
		case MEM_HEAP:
		case MEM_AVAILABLE:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			/*
			 * The kernel heap holds page tables, task structs and
			 * kernel stacks, so it must not be reachable from EL0 and
			 * must not be executable at any level. Memory a user task
			 * may touch needs its own mem_type, not this one.
			 */
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=true;
		break;
		case MEM_USER:
		case MEM_USER_CODE:
			/*
			 * The only mappings EL0 may touch. not_global tags the
			 * TLB entry with the ASID so it does not survive an
			 * address space switch, and priv_noexec keeps the
			 * kernel from ever executing user pages, which is what
			 * stops a stray jump into user memory from running.
			 */
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=true;
			tmp.block.not_global=true;
			tmp.block.priv_noexec=true;
			tmp.block.unpriv_noexec=type!=MEM_USER_CODE;
		break;
		case MEM_RESERVED:
			tmp.block.mair_index=MAIR_INDEX_NON_CACHE;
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
	if(!flags.bits.readable){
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
	if(unlikely(!item0||!item1))return false;
	table_desc e0={.value=item0->value};
	table_desc e1={.value=item1->value};
	if((e0.page==0)!=(e1.page==0))return false;
	e0.page=0,e1.page=0;
	return e0.value==e1.value;
}

bool mmu_item_compare_block_flags(table_desc*item,mem_type type,memory_map_flags flags){
	table_desc item1={.value=0};
	if(unlikely(!item||!item->valid))return false;
	mmu_item_fill_block_flags(&item1,type,flags);
	return mmu_item_compare_flags(item,&item1);
}

void mmu_item_set_next_tbl(
	table_desc*item,
	uint8_t level,
	mmu_table*next
){
	table_desc tmp;
	uintn_t phys;
	if(unlikely(!item||!next||level<0||level>=3))return;
	phys=mm_virt_to_phys((uintn_t)next);
	if(unlikely(phys==0||phys==UINTN_MAX)){
		log_error("cannot resolve mmu table %p to a physical address",next);
		return;
	}
	tmp.value=0,tmp.valid=true,tmp.type=TABLE_DESC_TABLE;
	tmp.page=ADDR_TO_PAGE(phys);
	// push the contents of the new table out, do not discard them
	cache_wb_data(next,sizeof(mmu_table));
	item->value=tmp.value;
	mem_barrier();
	cache_wb_data(item,sizeof(*item));
	arm_inv_tlb_el1();
}

void mmu_item_set_block(
	table_desc*item,
	uint8_t level,
	uint64_t phys,
	table_desc*template
){
	table_desc tmp;
	if(unlikely(!item||level<=0||level>3))return;
	tmp.value=template->value;
	tmp.valid=true;
	tmp.type=level==3?
		TABLE_DESC_BLOCK_L3:
		TABLE_DESC_BLOCK;
	tmp.page=ADDR_TO_PAGE(phys);
	item->value=tmp.value;
	mem_barrier();
	cache_wb_data(item,sizeof(*item));
	arm_inv_tlb_el1();
}

static int expand_block(table_desc*desc,uint8_t level){
	table_desc*item;
	uint8_t next_level=level+1;
	if(unlikely(!desc||level<=0||level>=3))RET(EINVAL);
	if(unlikely(!desc->valid||desc->type!=TABLE_DESC_BLOCK))RET(EBADF);
	mmu_table*next=mmu_alloc_tbl_noreclaim();
	if(WARN_WITH(!next,"Alloc mmu table failed"))RET(ENOMEM);
	size_t addend=ADDR_TO_PAGE(MMU_BLOCK_SIZE(next_level));
	for(size_t i=0;i<ARRAYLEN(next->entry);i++){
		item=&next->entry[i];
		item->value=desc->value;
		item->page+=addend*i;
		if(next_level==3)item->type=TABLE_DESC_BLOCK_L3;
	}
	mmu_item_set_next_tbl(desc,level,next);
	RET(0);
}

static int map_level(
	mmu_table*table,
	virt_addr_desc*virt,uint64_t*phys,size_t*len,
	table_desc*template,uint8_t level
){
	int r;
	bool update=false;
	mmu_table*next=NULL;
	table_desc*desc,old;
	if(unlikely(!table||!virt||!phys))RET(EINVAL);
	if(unlikely(!len||level>3))RET(EINVAL);
	size_t block=MMU_BLOCK_SIZE(level);
	uint16_t index=virt_level_index(*virt,level);
	if(unlikely(index>VIRT_LEVEL_INDEX_MAX))RET(ERANGE);
	desc=&table->entry[index];
	if((*len)>=block&&(virt->address%block)==0&&(*phys%block)==0&&level>0){
		if(desc->valid&&desc->type==TABLE_DESC_TABLE)
			old.value=desc->value,update=true;
		mmu_item_set_block(desc,level,*phys,template);
		// old is a stack copy, it has no page table slot to maintain
		if(update)mmu_free_subtree(old,level);
		(*phys)+=block,virt->address+=block,(*len)-=block;
		RET(0);
	}else if(level<3){
		if(desc->valid){
			if(desc->type==TABLE_DESC_BLOCK){
				r=expand_block(desc,level);
				if(unlikely(r!=0))return r;
			}
			if(desc->type==TABLE_DESC_TABLE){
				next=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc->page));
				if(!next||next==(void*)UINTN_MAX)RET(EFAULT);
			}else RET(ENOTSUP);
		}else if(WARN_WITH(
			!(next=mmu_alloc_tbl_noreclaim()),
			"Alloc mmu table failed"
		))RET(ENOMEM);
		else update=true;
		while((*len)>0&&virt_level_index(*virt,level)==index){
			r=map_level(next,virt,phys,len,template,level+1);
			if(likely(r==0))continue;
			if(update)mmu_free_tbl_rec(next,level+1);
			return r;
		}
		if(update)mmu_item_set_next_tbl(desc,level,next);
		RET(0);
	}else RET(ERANGE);
}

int mmu_map_virt_to_phy(
	mmu_table*table,
	uint64_t virt,
	uint64_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	table_desc template={.value=0};
	virt_addr_desc va={.address=virt};
	if(unlikely(len<=0))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1))RET(ERANGE);
	if(unlikely(virt%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely((uint64_t)len-1>UINT64_MAX-virt))RET(ERANGE);
	if(unlikely(phys%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely(phys>PHY_ADDR_MAX))RET(ERANGE);
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1-phys))RET(ERANGE);
	mmu_item_fill_block_flags(&template,type,flags);
	return map_level(table,&va,&phys,&len,&template,0);
}

static int unmap_level(
	mmu_table*table,
	virt_addr_desc*virt,
	size_t*len,
	uint8_t level
){
	int r;
	size_t i;
	table_desc*desc;
	bool update=false;
	if(unlikely(!table||!virt||!len||level>3))RET(EINVAL);
	size_t block=MMU_BLOCK_SIZE(level);
	uint16_t index=virt_level_index(*virt,level);
	if(unlikely(index>VIRT_LEVEL_INDEX_MAX))RET(ERANGE);
	desc=&table->entry[index];
	if(unlikely(!desc->valid))RET(EFAULT);
	if(desc->type==TABLE_DESC_TABLE&&level<3){
		mmu_table*next=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc->page));
		if(unlikely(!next||next==(void*)UINTN_MAX))RET(EFAULT);
		while((*len)>0&&virt_level_index(*virt,level)==index){
			r=unmap_level(next,virt,len,level+1);
			if(likely(r==0))continue;
			return r;
		}
		update=true;
		for(i=0;i<ARRAYLEN(next->entry);i++)
			if(next->entry[i].valid)update=false;
		if(update)mmu_free_item_rec(desc,level);
		cache_inv_data(table,sizeof(mmu_table));
		RET(0);
	}else if(block>*len&&level<3){
		r=expand_block(desc,level);
		if(unlikely(r!=0))return r;
		return unmap_level(table,virt,len,level);
	}else if(likely((*len)>=block)){
		mmu_free_item_rec(desc,level);
		*len-=block,virt->address+=block;
		RET(0);
	}else RET(EFAULT);
}

int mmu_unmap_virt(
	mmu_table*table,
	uint64_t virt,
	size_t len
){
	virt_addr_desc va={.address=virt};
	if(unlikely(len<=0))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	if(unlikely(len>=PHY_ADDR_MAX))RET(ERANGE);
	if(unlikely(virt%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely((uint64_t)len-1>UINT64_MAX-virt))RET(ERANGE);
	return unmap_level(table,&va,&len,0);
}

int mmu_early_init_table(void){
	int r;
	mmu_table*root0,*root1;
	memory_map_flags flags={.num=MEM_FLAG_RWX};
	arch_set_boot_status(0x7521);
	if(arm_read_current_el().EL!=CURR_EL1)return -1;
	arch_set_boot_status(0x7522);
	arm_disable_mmu_cache_el1();
	arch_set_boot_status(0x7523);
	arm64_default_tcr=setup_tcr(PHY_ADDR_BITS);
	arch_set_boot_status(0x7524);
	arm64_default_mair=setup_mair();
	arch_set_boot_status(0x7525);
	arm_write_tcr_el1(arm64_default_tcr);
	arm_write_mair_el1(arm64_default_mair);
	arch_set_boot_status(0x7526);
	uint64_t start=(uint64_t)image_phy_start;
	size_t size=(void*)&kernel_end-(void*)&kernel_start;
	PANIC_IF(!(root0=mmu_alloc_tbl()),"Alloc linear table failed");
	PANIC_IF(!(root1=mmu_alloc_tbl()),"Alloc virtual table failed");
	PANIC_IF(VIRT_KERNEL_START+size>=VIRT_KERNEL_END,"Kernel too large");
	arch_set_boot_status(0x7527);
	r=mmu_map_virt_to_phy(root0,start,start,size,MEM_KERNEL,flags);
	PANIC_IF(r!=0,"Map linear kernel failed: %s",strerror(r));
	arch_set_boot_status(0x7528);
	r=mmu_map_virt_to_phy(root1,VIRT_KERNEL_START,start,size,MEM_KERNEL,flags);
	PANIC_IF(r!=0,"Map virtual kernel failed: %s",strerror(r));
	arch_set_boot_status(0x7529);
	mmu_linear_table=root0;
	mmu_virtual_table=root1;
	arch_set_boot_status(0x752A);
	arm_set_mmu_table0_el1(root0);
	arch_set_boot_status(0x752B);
	arm_set_mmu_table1_el1(root1);
	arch_set_boot_status(0x752C);
	arm_enable_stack_align_check_el1();
	arch_set_boot_status(0x752D);
	arm_enable_mmu_cache_el1();
	arch_set_boot_status(0x752E);
	return 0;
}

int mmu_early_init_post_table(void){
	tcr_data tcr;
	if(arm_read_current_el().EL!=CURR_EL1)return -1;
	tcr=arm_read_tcr_el1();
	tcr.r.l.EPD0=true;
	arm_write_tcr_el1(tcr);
	arm_set_mmu_table0_el1(NULL);
	mem_barrier();
	return 0;
}
