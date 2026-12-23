/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Init memory management and MMU
 *
 */

#define TAG "mm"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>

/* kexec hand-over reclaim (arm64 fmreclaim.c); nothing elsewhere. */
weak_func void mm_fmreclaim_early(void){}
weak_func void mm_fmreclaim_hold(void){}
weak_func size_t mm_fmreclaim_metadata_ranges(mm_fmreclaim_range*ranges,size_t cap){
	(void)ranges;
	(void)cap;
	return 0;
}

/*
 * Device resources can be mapped before the physical map exists. Keep the
 * direct aliases they establish so the dynamic reserved-memory allocator
 * cannot later hand the same RAM to a no-map node.
 */
#define EARLY_ALIAS_MAX 64
static struct mm_early_alias_range early_aliases[EARLY_ALIAS_MAX];
static size_t early_alias_count;
static bool early_alias_pending;

static struct mm_early_alias_ram early_alias_live_ram(void){
	return (struct mm_early_alias_ram){
		.tree=fdt_address,.efi=mm_uefi_live_map(),.efi_pending=mm_uefi_map_pending(),
	};
}

static bool early_alias_overlaps_ram(const struct mm_early_alias_ram*ram,uint64_t base,size_t len,bool*unknown){
	uint64_t end=base+len,ram_base,ram_len;
	bool has_ram=false;
	if(unknown)*unknown=false;
	if(ram->tree&&!fdt_check_header(ram->tree)){
		for(int index=0;fdt_get_memory(ram->tree,index,&ram_base,&ram_len);index++){
			if(!ram_len||ram_base>UINT64_MAX-ram_len)continue;
			has_ram=true;
			if(base<ram_base+ram_len&&ram_base<end)return true;
		}
	}
	if(mm_uefi_map_ram_overlap(ram->efi,base,len,base,len))return true;
	/*
	 * RAM that only the EFI map lists cannot be told apart until that map is
	 * imported. An imported map decides alone when the tree has no memory node.
	 */
	if(unknown)*unknown=ram->efi_pending||(!has_ram&&!ram->efi);
	return false;
}

static bool early_alias_record(const struct mm_early_alias_ram*ram,struct mm_early_alias_range*aliases,
	size_t*count,size_t capacity,bool*incomplete,bool*pending,uint64_t base,size_t len){
	uint64_t start=base,end;
	if(!aliases||!count||!len||start>UINT64_MAX-len||(incomplete&&*incomplete))return false;
	bool unknown=false;
	bool merged=false;
	if(!early_alias_overlaps_ram(ram,start,len,&unknown)&&!unknown)return false;
	if(unknown&&pending)*pending=true;
	end=start+len;
	for(size_t i=0;i<*count;){
		if(start>aliases[i].end||end<aliases[i].base){i++;continue;}
		if(start>aliases[i].base)start=aliases[i].base;
		if(end<aliases[i].end)end=aliases[i].end;
		aliases[i]=aliases[--(*count)];
		i=0;
	}
	if(*count>=capacity){
		size_t first=SIZE_MAX,second=SIZE_MAX;
		uint64_t best_gap=UINT64_MAX;
		if(capacity<2||*count<2){
			if(incomplete)*incomplete=true;
			return true;
		}
		/* Keep the conservative range tight: merge the closest pair, not the
		 * whole table, so a later no-map allocation can still find a slot. */
		for(size_t i=0;i<*count;i++)for(size_t j=i+1;j<*count;j++){
			size_t low=i,high=j;
			if(aliases[low].base>aliases[high].base){
				low=j;
				high=i;
			}
			uint64_t gap=aliases[high].base<=aliases[low].end?0:
				aliases[high].base-aliases[low].end;
			if(first==SIZE_MAX||gap<best_gap||(gap==best_gap&&
				aliases[low].base<aliases[first].base)){
				first=low;
				second=high;
				best_gap=gap;
			}
		}
		if(first==SIZE_MAX||second==SIZE_MAX){
			if(incomplete)*incomplete=true;
			return true;
		}
		merged=true;
		if(aliases[first].base>aliases[second].base){
			size_t swap=first;
			first=second;
			second=swap;
		}
		if(aliases[second].end>aliases[first].end)aliases[first].end=aliases[second].end;
		aliases[second]=aliases[--(*count)];
	}
	aliases[*count].base=start;
	aliases[(*count)++].end=end;
	return merged;
}

void mm_phy_early_alias_record(uint64_t base,size_t len){
	bool no_slot=false;
	if(mm_phy_is_initialized())return;
	struct mm_early_alias_ram ram=early_alias_live_ram();
	if(early_alias_record(&ram,early_aliases,&early_alias_count,EARLY_ALIAS_MAX,
		&no_slot,&early_alias_pending,base,len)){
		if(no_slot)log_error("cannot record early direct-map alias: no merge slot");
		else log_warn("early direct-map alias table full; merged the closest ranges");
	}
}

void mm_phy_early_alias_record_raw(uint64_t base,size_t len){mm_phy_early_alias_record(base,len);}

/* Drop the aliases that are not RAM; true while some cannot be decided yet. */
static bool early_alias_classify(const struct mm_early_alias_ram*ram,
	struct mm_early_alias_range*aliases,size_t*count){
	size_t kept=0;
	bool pending=false;
	for(size_t i=0;i<*count;i++){
		uint64_t base=aliases[i].base,end=aliases[i].end;
		bool unknown=false;
		if(end<=base||(!early_alias_overlaps_ram(ram,base,end-base,&unknown)&&!unknown))continue;
		if(unknown)pending=true;
		aliases[kept++]=aliases[i];
	}
	*count=kept;
	return pending;
}

#ifdef CONFIG_FULL_SELFTEST
void mm_phy_early_alias_clear(void){early_alias_count=0;early_alias_pending=false;}
bool mm_phy_early_alias_test_record(void*tree,struct mm_early_alias_range*aliases,size_t*count,
	size_t capacity,bool*incomplete,uint64_t base,size_t len){
	struct mm_early_alias_ram ram={.tree=tree};
	return early_alias_record(&ram,aliases,count,capacity,incomplete,(bool*)0,base,len);
}
bool mm_phy_early_alias_test_classify(const struct mm_early_alias_ram*ram,
	struct mm_early_alias_range*aliases,size_t*count){
	return early_alias_classify(ram,aliases,count);
}
#endif

void mm_phy_early_alias_classify(void){
	if(!early_alias_pending||mm_uefi_map_pending())return;
	struct mm_early_alias_ram ram=early_alias_live_ram();
	early_alias_pending=early_alias_classify(&ram,early_aliases,&early_alias_count);
}

bool mm_phy_early_alias_complete(void){mm_phy_early_alias_classify();return true;}
bool mm_phy_early_alias_conflicts(uint64_t base,uint64_t len){
	uint64_t end;
	if(!len||base>UINT64_MAX-len)return true;
	end=base+len;
	for(size_t i=0;i<early_alias_count;i++)if(base<early_aliases[i].end&&end>early_aliases[i].base)return true;
	return false;
}
uint64_t mm_phy_early_alias_limit(uint64_t base,uint64_t len){
	uint64_t end,limit=UINT64_MAX;
	mm_phy_early_alias_classify();
	if(!len||base>UINT64_MAX-len)return base;
	end=base+len;
	for(size_t i=0;i<early_alias_count;i++)if(base<early_aliases[i].end&&end>early_aliases[i].base&&early_aliases[i].base<limit)limit=early_aliases[i].base;
	return limit;
}

void mm_init(void){
	mm_phy_init();
	mm_mem_init();
	mm_fmreclaim_hold();
}

weak_func bool mm_arch_exec_implies_read(void)
{
	return false;
}

weak_func bool mm_arch_user_range_valid(uintn_t address,size_t size)
{
	(void)address;
	(void)size;
	return true;
}

weak_func void mm_mmu_init(void){
	log_warn("mmu not implemented, skip configure mmu");
}

weak_func int mm_mmu_prepare_boot(size_t ram_size){
	(void)ram_size;
	return 0;
}

weak_func void mm_mmu_update(memory_map*item){
	(void)item;
	log_warn("mmu update not implemented, skip update mmu");
}

weak_func uintn_t mm_map_kernel_phy_block(uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	(void)len;
	(void)type;
	(void)flags;
	log_warn("mmu map memory does not implemented, return address directly");
	return phys;
}

uintn_t mm_map_kernel_phy_mem(uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	uintn_t virt_base=round_down(phys,PAGE_SIZE);
	uintn_t virt_off=phys-virt_base;
	size_t span,virt_len;
	if(unlikely(!len)){
		SETERR(EINVAL);
		return 0;
	}
	if(unlikely(len>SIZE_MAX-virt_off)){
		SETERR(ERANGE);
		return 0;
	}
	span=len+virt_off;
	if(unlikely(span>SIZE_MAX-(PAGE_SIZE-1))){
		SETERR(ERANGE);
		return 0;
	}
	virt_len=round_up(span,PAGE_SIZE);
	/* Early device resources precede the physical map scan. */
	bool nomap=mm_phy_is_initialized()?mm_phy_range_nomap(virt_base,virt_len):
		mm_fdt_range_nomap(virt_base,virt_len);
	if(nomap){
		void*alias=vmap_phys(virt_base,virt_len,type,flags);
		return alias?(uintn_t)alias+virt_off:0;
	}
	/*
	 * The first physical page is deliberately inaccessible in the linear
	 * window as a null-address guard. A real MMIO device may still live there
	 * (QEMU's first CFI bank does), so give that range an unrelated virtual
	 * alias instead of weakening the guard mapping.
	 */
	if(unlikely(virt_base==0&&mm_phy_is_initialized())){
		void*alias=vmap_phys_zero(virt_len,type,flags);
		return alias?(uintn_t)alias+virt_off:0;
	}
	memory_map request={
		.base=virt_base,.size=virt_len,.type=type,.flags=flags
	};
	int conflict=mm_phy_mapping_conflict_check(&request);
	if(conflict){
		SETERR(conflict);
		return 0;
	}
	uintn_t virt=mm_map_kernel_phy_block(virt_base,virt_len,type,flags);
	/*
	 * mm_map_kernel_phy_block() reports failure as 0, not UINTN_MAX.
	 * Checking the wrong sentinel used to turn a failed mapping into the
	 * small bogus pointer virt_off, which callers then used for MMIO.
	 */
	if(unlikely(virt==0))return 0;
	if(type!=MEM_MMIO)mm_phy_early_alias_record(virt_base,virt_len);
	return virt_off+virt;
}

weak_func bool mm_virt_is_normal(const void*address,size_t size){
	(void)address;
	(void)size;
	return true;
}
