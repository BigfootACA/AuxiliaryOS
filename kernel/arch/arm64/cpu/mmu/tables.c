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
#include<string.h>
#include"mmu-private.h"
#include"bbm-events.h"
#include<arch/arm64/mmu-upper.h>
#include<kernel/mm/inventory-capture.h>
#include<kernel/mm/unusable.h>

spinlock arm64_kernel_mapping_lock=spinlock_initiator;
REGISTER_MM_INVENTORY_LOCK(kernel_mapping,&arm64_kernel_mapping_lock);
#ifdef CONFIG_SELFTEST
static table_desc*bbm_test_slot;
static void(*bbm_test_hook)(unsigned,uint64_t);

void arm64_mmu_bbm_test_install(table_desc*slot,void(*hook)(unsigned,uint64_t)){
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	bbm_test_slot=slot;
	bbm_test_hook=hook;
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
}

static void bbm_event_emit(table_desc*slot,unsigned event,uint64_t value){
	if(slot==bbm_test_slot&&bbm_test_hook)bbm_test_hook(event,value);
}
#else
#define bbm_event_emit(slot,event,value) do{}while(0)
#endif

bool mm_inventory_kernel_executable(uintn_t physical){
	uint8_t level=0;
	bool executable=false;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	table_desc*descriptor=mmu_lookup_map(mm_phys_to_virt(physical),&level);
	if(descriptor&&descriptor->valid&&level>0&&level<=3)executable=!descriptor->block.priv_noexec;
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return executable;
}

size_t mm_inventory_kernel_execute_span_locked(uintn_t physical,size_t size,bool*executable){
	if(!executable||!size||physical%PAGE_SIZE||size%PAGE_SIZE||physical>UINTN_MAX-size)return 0;
	uint8_t level=0;
	uintn_t virtual=mm_phys_to_virt(physical);
	size_t span=PAGE_SIZE;
	bool execute=false;
	table_desc*descriptor=mmu_lookup_map(virtual,&level);
	if(descriptor&&descriptor->valid&&level>0&&level<=3){
		execute=!descriptor->block.priv_noexec;
		size_t block=MMU_BLOCK_SIZE(level);
		span=block-(virtual&(block-1));
	}
	*executable=execute;
	return MIN(span,size);
}

size_t mm_inventory_kernel_execute_span(uintn_t physical,size_t size,bool*executable){
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	size_t span=mm_inventory_kernel_execute_span_locked(physical,size,executable);
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return span;
}

mmu_table*mmu_linear_table=NULL;
mmu_table*mmu_virtual_table=NULL;
tcr_data arm64_default_tcr;
mair_data arm64_default_mair;

// guards the static mmu_tbl pool bitmap, which several cpus can allocate from
static spinlock mmu_tbl_lock=spinlock_initiator;

tcr_data arm64_mmu_setup_tcr(uintn_t bits){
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

mair_data arm64_mmu_setup_mair(void){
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

static void mmu_update_part(memory_map*item){
	int r;
	uintn_t virt;
	if(item->flags.bits.nomap){
		virt=mm_phys_to_virt(item->base);
		size_t size=virt==UINTN_MAX?0:MIN(item->size,VIRT_MEMORY_SIZE-item->base);
		r=size?mmu_unmap_virt_sparse(arm64_mmu_kernel_root(),virt,size):0;
		if(!r)r=mmu_unmap_virt_sparse((void*)mm_phys_to_virt((uintn_t)mmu_linear_table),item->base,item->size);
		PANIC_IF(r,"cannot exclude no-map range 0x%"FMT_H64": %s",item->base,strerror(r));
		return;
	}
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

/*
 * A kexec handover's unusable pages are never mapped: memory lent to another
 * VM faults even on a speculative fill. RAM entries map their usable runs;
 * any other entry (a reserved or reusable node inside the old system's RAM,
 * or one added later, say a write-combine framebuffer) skips marked pages.
 * The pool keeps an L3 table for every 2 MiB of RAM, so page-sized runs fit.
 * No-map entries are only unmapped, whole.
 */
void mm_mmu_update(memory_map*item){
	if(unlikely(!item))return;
	if(item->type==MEM_RESERVED&&!strcmp(item->name,"fmreclaim")){
		mmu_update_part(item);
		return;
	}
	if(item->flags.bits.nomap||!mm_unusable_active()){
		mmu_update_part(item);
		return;
	}
	bool ram=item->type==MEM_AVAILABLE||item->type==MEM_HEAP;
	uintn_t at=item->base,end=item->base+item->size;
	size_t run;
	for(;(run=ram?mm_usable_next(&at,end):mm_unmarked_next(&at,end));at+=run){
		memory_map part=*item;
		part.base=at;
		part.size=run;
		mmu_update_part(&part);
	}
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
	arm64_mmu_log_table_cost();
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

mmu_table*arm64_mmu_alloc_table_noreclaim(void){
	page*p;
	mmu_table*ret=arm64_mmu_alloc_boot_table();
	bool buddy_ready = mm_page_total_count() > 0;

	/*
	 * The buddy allocator can supply tables while the remaining RAM banks are
	 * being mapped, before slab initialization. Mapping callers can hold
	 * mm->lock, so keep allocation non-reclaiming and retain the boot pool as
	 * an emergency source for low-memory progress.
	 */
	if (!ret&&buddy_ready) {
		p = alloc_pages_flags(0, 0);
		if (p)
			ret = page_to_virt(p);
	}
	if(!ret)ret=mmu_alloc_pool_tbl();
	/* Page-granular metadata mappings precede the first buddy admission. */
	if(!ret&&!buddy_ready&&mm_early_is_ready())ret=mm_early_alloc(PAGE_SIZE,PAGE_SIZE);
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
	mmu_table*ret=arm64_mmu_alloc_table_noreclaim();
	if(ret)return ret;
	/*
	 * Root-table callers do not hold an address-space lock. They may reclaim
	 * after all non-blocking sources have been exhausted.
	 */
	if(likely(mm_slab_is_ready())){
		p=alloc_pages_flags(0,MM_ALLOC_RECLAIM|MM_ALLOC_OOM|MM_ALLOC_RESERVE);
		if(p)ret=page_to_virt(p);
	}
	if(unlikely(!ret))EPRET(ENOMEM);
	memzero(ret,PAGE_SIZE);
	return ret;
}

void mmu_free_tbl(mmu_table*tbl){
	if(WARN_ON(((uintn_t)tbl)%PAGE_SIZE!=0))return;
	if(arm64_mmu_free_boot_table(tbl))return;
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

static bool leaf_user_exec(table_desc desc){
	return desc.block.accessible&&desc.block.unpriv_access&&!desc.block.unpriv_noexec;
}

/*
 * Zero a live descriptor and release whatever it pointed at.
 *
 * dsc has to point at the descriptor inside its page table: the cache and
 * TLB maintenance below operates on that address. Passing a stack copy would
 * make dc cvac clean an unrelated line of the caller's frame.
 */
void arm64_mmu_inventory_leaf(table_desc desc,uint8_t level,bool add){
	if(!desc.valid||!level||level>3)return;
	if(level<3&&desc.type==TABLE_DESC_TABLE)return;
	if(desc.block.not_global)
		mm_inventory_user_mapping(ADDR_FROM_PAGE(desc.page),MMU_BLOCK_SIZE(level),leaf_user_exec(desc),add);
	if(desc.block.accessible&&!desc.block.priv_noexec)
		mm_inventory_privileged_mapping(ADDR_FROM_PAGE(desc.page),MMU_BLOCK_SIZE(level),add);
}

// arm64_mmu_inventory_leaf for the entries of a last-level table, user pages many at a time
void arm64_mmu_inventory_pages(const table_desc*item,size_t count,bool add){
	uintn_t physical[32];
	size_t n=0;
	bool executable=false;
	for(size_t i=0;i<count;i++){
		table_desc desc=item[i];
		if(!desc.valid)continue;
		if(!desc.block.not_global||(desc.block.accessible&&!desc.block.priv_noexec)){
			arm64_mmu_inventory_leaf(desc,3,add);
			continue;
		}
		if(n==ARRAYLEN(physical)||(n&&leaf_user_exec(desc)!=executable)){
			mm_inventory_user_pages(physical,n,executable,add);
			n=0;
		}
		executable=leaf_user_exec(desc);
		physical[n++]=ADDR_FROM_PAGE(desc.page);
	}
	if(n)mm_inventory_user_pages(physical,n,executable,add);
}

void mmu_free_item_rec(table_desc*dsc,uint8_t level){
	table_desc old;
	mmu_table*next_tbl;
	if(!dsc||!dsc->valid)return;
	old.value=dsc->value;
	next_tbl=old.type==TABLE_DESC_TABLE&&level<3?
		(void*)mm_phys_to_virt(ADDR_FROM_PAGE(old.page)):NULL;
	if(next_tbl==(void*)UINTN_MAX)next_tbl=NULL;
	mm_inventory_update_begin();
	arm64_mmu_inventory_leaf(old,level,false);
	/*
	 * Break the hardware walk before returning a child table to the page
	 * allocator. Otherwise another CPU can follow the still-valid parent
	 * descriptor after the child page has already been reused.
	 */
	dsc->value=0;
	if(!level)arm64_mmu_upper_slot_changed_locked(dsc);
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
	mm_inventory_update_end();
}

void mmu_clear_page_leaf_deferred(table_desc*dsc){
	if(!dsc||!dsc->valid)return;
	mmu_clear_page_leaves_deferred(dsc,1);
}

void mmu_clear_page_leaves_deferred(table_desc*dsc,size_t count){
	if(!dsc||!count)return;
	arm64_mmu_inventory_pages(dsc,count,false);
	for(size_t i=0;i<count;i++)if(dsc[i].valid)dsc[i].value=0;
	// starts with a barrier of its own, after every store above
	cache_wb_data(dsc,count*sizeof(*dsc));
}

// release the subtree hanging off a descriptor we no longer own a slot for
void arm64_mmu_free_subtree(table_desc dsc,uint8_t level){
	mmu_table*next_tbl;
	if(!dsc.valid||dsc.type!=TABLE_DESC_TABLE||level>=3)return;
	next_tbl=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(dsc.page));
	if(!next_tbl||next_tbl==(void*)UINTN_MAX)return;
	mmu_free_tbl_rec(next_tbl,level+1);
}

void arm64_mmu_free_retired_subtree(table_desc dsc,uint8_t level){
	if(!dsc.valid||level>3)return;
	if(dsc.type!=TABLE_DESC_TABLE||level==3){
		arm64_mmu_inventory_leaf(dsc,level,false);
		return;
	}
	mmu_table*table=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(dsc.page));
	if(!table||table==(void*)UINTN_MAX)return;
	/* The caller already completed broadcast retirement of the detached
	 * parent. These descendants can no longer participate in a hardware
	 * walk, so their inventory release needs no further TLB invalidation. */
	for(unsigned index=0;index<ARRAYLEN(table->entry);index++)
		arm64_mmu_free_retired_subtree(table->entry[index],level+1);
	mmu_free_tbl(table);
}

void mmu_free_tbl_rec(mmu_table*tbl,uint8_t level){
	size_t i;
	/*
	 * The entries of a level N table are level N descriptors.
	 * Passing level+1 here made the recursion skip a level and leak every
	 * level 3 table below a level 2 one.
	 */
	if(level<=3)for(i=0;i<ARRAYLEN(tbl->entry);i++)
		mmu_free_item_rec(&tbl->entry[i],level);
	mmu_free_tbl(tbl);
}

void arm64_mmu_fill_block_flags(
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
			tmp.block.exec_synced=flags.bits.exec_synced;
			tmp.block.replace=flags.bits.replace;
		break;
		case MEM_RESERVED:
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
			tmp.block.accessible=true;
			tmp.block.unpriv_access=false;
			tmp.block.unpriv_noexec=true;
			tmp.block.priv_noexec=true;
		break;
		case MEM_FIRMWARE:
			/* Firmware tables live in RAM. Match the later WB direct map;
			 * explicit UC/WT firmware attributes are applied below. */
			tmp.block.mair_index=MAIR_INDEX_WRITE_BACK;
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
	if((type==MEM_FIRMWARE&&(flags.bits.uncached||flags.bits.unbuffered))||
		(type==MEM_RESERVED&&flags.bits.uncached))
		PANIC_IF(tmp.block.mair_index!=MAIR_INDEX_NON_CACHE,
			"uncached memory did not select the Normal non-cacheable MAIR index");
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
	arm64_mmu_fill_block_flags(&item1,type,flags);
	return mmu_item_compare_flags(item,&item1);
}

int arm64_mmu_table_descriptor(mmu_table*next,table_desc*desc){
	uintn_t phys;
	if(!next||!desc)return EINVAL;
	phys=mm_virt_to_phys((uintn_t)next);
	if(!phys||phys==UINTN_MAX||phys%PAGE_SIZE)return EFAULT;
	*desc=(table_desc){.value=0};
	desc->valid=true,desc->type=TABLE_DESC_TABLE,desc->page=ADDR_TO_PAGE(phys);
	return 0;
}

static bool exec_page_ram(uintn_t phys){
	page*p=phys_to_page(phys);
	if(p&&(p->properties&PAGE_PROP_MANAGED))return true;
	memory_map map;
	if(!mm_lookup_phy_map_item(&map,phys)||phys-map.base>map.size||
		PAGE_SIZE>map.size-(phys-map.base))return false;
	return map.type==MEM_AVAILABLE||map.type==MEM_HEAP||map.type==MEM_KERNEL;
}

static void sync_user_exec(uintn_t phys,size_t size){
	void*start=NULL;
	size_t bytes=0;
	for(size_t off=0;off<size;off+=PAGE_SIZE){
		uintn_t alias=mm_phys_to_virt(phys+off);
		bool ram=alias!=UINTN_MAX&&exec_page_ram(phys+off)&&
			mm_virt_is_normal((void*)alias,PAGE_SIZE);
		if(bytes&&(!ram||alias!=(uintn_t)start+bytes)){
			cache_inv_ins(start,bytes);
			bytes=0;
		}
		if(!ram)continue;
		if(!bytes)start=(void*)alias;
		bytes+=PAGE_SIZE;
	}
	if(bytes)cache_inv_ins(start,bytes);
}

table_desc arm64_mmu_block_descriptor(uint8_t level,uint64_t phys,table_desc*template){
	table_desc tmp;
	tmp.value=template->value;
	tmp.valid=true;
	tmp.type=level==3?
		TABLE_DESC_BLOCK_L3:
		TABLE_DESC_BLOCK;
	tmp.page=ADDR_TO_PAGE(phys);
	tmp.block.exec_synced=tmp.block.replace=false;
	/* Non-memory PFNs need not have a normal kernel alias. */
	if(!template->block.exec_synced&&tmp.block.accessible&&tmp.block.unpriv_access&&!tmp.block.unpriv_noexec)
		sync_user_exec(phys,MMU_BLOCK_SIZE(level));
	return tmp;
}

void arm64_mmu_replace_descriptor(table_desc*item,uint8_t level,table_desc tmp,bool live){
	bool changed=item->valid&&item->value!=tmp.value;
	bool bbm=changed&&!live;
	if(bbm){
		item->value=0;
		bbm_event_emit(item,BBM_WRITE_INVALID,item->value);
		mem_barrier();
		cache_wb_data(item,sizeof(*item));
		bbm_event_emit(item,BBM_BARRIER,0);
		arm_inv_tlb_el1();
		bbm_event_emit(item,BBM_TLBI,0);
		mem_barrier();
		bbm_event_emit(item,BBM_BARRIER2,0);
	}
	item->value=tmp.value;
	bbm_event_emit(item,BBM_WRITE_VALID,item->value);
	if(!level)arm64_mmu_upper_slot_changed_locked(item);
	mem_barrier();
	cache_wb_data(item,sizeof(*item));
	if(!level||changed)arm_inv_tlb_el1();
	else arm_ins_sync_barrier();
	bbm_event_emit(item,BBM_FINISH,0);
}

static int replace_checked(table_desc*item,uint8_t level,table_desc next,uint64_t address,bool live){
	(void)address;
	if(live&&!arm64_mmu_live_change_safe(*item,next,level,arm64_mmu_has_bbml2(NULL)))return EBUSY;
	arm64_mmu_replace_descriptor(item,level,next,live);
	return 0;
}

int mmu_item_set_next_tbl(table_desc*item,uint8_t level,mmu_table*next,uint64_t address,bool live){
	table_desc desc;
	if(!item||level>=3)return EINVAL;
	int error=arm64_mmu_table_descriptor(next,&desc);
	if(error)return error;
	cache_wb_data(next,sizeof(*next));
	return replace_checked(item,level,desc,address,live);
}

int mmu_item_set_block(table_desc*item,uint8_t level,uint64_t phys,table_desc*template,uint64_t address,bool live){
	if(!item||!template||!level||level>3)return EINVAL;
	return replace_checked(item,level,arm64_mmu_block_descriptor(level,phys,template),address,live);
}
