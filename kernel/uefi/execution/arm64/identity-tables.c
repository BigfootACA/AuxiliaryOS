/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/tlb.h>
#include<kernel/virt/vm.h>
#include<reference/current_el.h>

typedef struct identity_cursor{
	efi_arm64_cpu_state*state;
	list*next;
	vm_area*area;
	uint32_t prot;
}identity_cursor;

/* Patched code pages map a shadow but keep their original identity view. */
static bool eligible(efi_arm64_cpu_state*state,const vm_area*area,uint32_t*prot){
	if(area->end<=area->start||!(area->flags&VM_PINNED)||!area->pinned||area->offset<0)return false;
	if(efi_arm64_patch_identity_locked(state,area,prot))return true;
	*prot=area->prot;
	if(!(area->prot&VM_READ))return false;
	uint64_t physical=mm_pinned_phys(area->pinned);
	return physical<=UINT64_MAX-(uint64_t)area->offset&&physical+(uint64_t)area->offset==area->start;
}

static uint64_t leaf_value(const efi_arm64_cpu_state*state,const vm_area*area,uint32_t prot,uint64_t address){
	if(!area||area->start>address)return 0;
	uint64_t value=address|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT|EFI_ARM64_TABLE_AF|EFI_ARM64_TABLE_ATTR;
	/* Blocks exist only where no page may differ, so this is per page. */
	switch(efi_domain_page_cache_locked(state->domain,address)){
		case EFI_PAGE_CACHE_UC:
			/* Device memory is never executed. */
			value|=EFI_ARM64_TABLE_MAIR_DEVICE;
			prot&=~VM_EXEC;
			break;
		case EFI_PAGE_CACHE_WC:value|=EFI_ARM64_TABLE_MAIR_NC;break;
		case EFI_PAGE_CACHE_WT:value|=EFI_ARM64_TABLE_MAIR_WT;break;
		default:break;
	}
	if(!(prot&VM_WRITE))value|=EFI_ARM64_TABLE_RO;
	if(!(prot&VM_EXEC)){
		value|=EFI_ARM64_TABLE_UXN;
		if(state->translation.regime!=ARM64_STAGE1_REGIME_EL2)value|=EFI_ARM64_TABLE_PXN;
	}
	return value;
}

/* A whole 2 MiB inside one identity area maps as a block: a domain of
 * gigabytes otherwise has a million leaves to revisit on every change. */
#define BLOCK_LEVEL 2U
#define BLOCK_SHIFT (EFI_ARM64_TABLE_PAGE_SHIFT+9U)

static bool covers(const vm_area*area,uint64_t address,unsigned shift){
	return area&&area->start<=address&&area->end-address>=(UINT64_C(1)<<shift);
}

static bool cache_hinted(const efi_arm64_cpu_state*state,uint64_t address,unsigned shift){
	return efi_domain_cache_hinted_locked(state->domain,address,address+(UINT64_C(1)<<shift));
}

static bool device_overlaps(const efi_arm64_cpu_state*state,uint64_t address,unsigned shift){
	for(unsigned i=0;i<state->device_window_count;i++){
		const efi_arm64_device_window*window=&state->device_windows[i];
		if(window->base<address+(UINT64_C(1)<<shift)&&address<window->base+window->size)return true;
	}
	return false;
}

static uint64_t device_leaf(uint64_t address){
	return address|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT|EFI_ARM64_TABLE_AF|EFI_ARM64_TABLE_DEVICE|
		EFI_ARM64_TABLE_PXN|EFI_ARM64_TABLE_UXN;
}

static vm_area*next_area(identity_cursor*cursor,uint64_t address){
	if(cursor->area&&cursor->area->end>address)return cursor->area;
	cursor->area=NULL;
	while(cursor->next){
		vm_area*area=container_of(cursor->next,vm_area,node);
		cursor->next=list_next(cursor->next);
		if(area->end>address&&eligible(cursor->state,area,&cursor->prot)){
			cursor->area=area;
			return area;
		}
	}
	return NULL;
}

static int table_exists(efi_arm64_cpu_state*state,uint64_t address,unsigned target,bool*exists){
	uint64_t*table=efi_arm64_table_pointer(state,state->root);
	if(!table)return EFAULT;
	*exists=false;
	for(unsigned level=0;level<target;level++){
		unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
		unsigned index=(address>>shift)&(EFI_ARM64_TABLE_ENTRIES-1);
		uint64_t entry=__atomic_load_n(table+index,__ATOMIC_ACQUIRE);
		if(!(entry&EFI_ARM64_TABLE_VALID))return 0;
		/* A block is replaced by a table once partly unmapped. */
		if(!(entry&EFI_ARM64_TABLE_NEXT))return level==BLOCK_LEVEL?0:EFAULT;
		table=efi_arm64_table_pointer(state,entry&EFI_ARM64_TABLE_ADDRESS);
		if(!table)return EFAULT;
	}
	*exists=true;
	return 0;
}

static int missing_tables(efi_arm64_cpu_state*state,size_t*needed){
	/* Ordered VMA branches deduplicate each level, including descendants of
	 * a missing parent. Count table pages rather than visiting every data page. */
	uint64_t last[3]={UINT64_MAX,UINT64_MAX,UINT64_MAX};
	*needed=0;
	for(list*node=list_first(state->domain->mm->areas);node;node=list_next(node)){
		container_val(area,node,vm_area,node);
		uint32_t prot;
		if(!eligible(state,area,&prot))continue;
		for(unsigned level=1;level<=3;level++){
			unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(4U-level);
			uint64_t first=area->start>>shift,end=(area->end-1)>>shift;
			if(last[level-1]!=UINT64_MAX&&first<=last[level-1])first=last[level-1]+1;
			for(uint64_t key=first;key<=end;key++){
				bool exists;
				if(level==BLOCK_LEVEL+1&&covers(area,key<<shift,shift)&&!cache_hinted(state,key<<shift,shift))continue;
				int error=table_exists(state,key<<shift,level,&exists);
				if(error)return error;
				if(!exists){
					if(*needed==SIZE_MAX)return EOVERFLOW;
					(*needed)++;
				}
			}
			last[level-1]=end;
		}
	}
	/* Device windows' branches, possibly counted twice: spare pages. */
	for(unsigned i=0;i<state->device_window_count;i++){
		const efi_arm64_device_window*window=&state->device_windows[i];
		for(unsigned level=1;level<=3;level++){
			unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(4U-level);
			uint64_t first=window->base>>shift,end=(window->base+window->size-1)>>shift;
			for(uint64_t key=first;key<=end;key++){
				bool exists;
				int error=table_exists(state,key<<shift,level,&exists);
				if(error)return error;
				if(!exists){
					if(*needed==SIZE_MAX)return EOVERFLOW;
					(*needed)++;
				}
			}
		}
	}
	return 0;
}

#define EFI_ARM64_TABLE_ATTRINDX (UINT64_C(7)<<2)

/* Invalidates what any CPU cached from these tables. Only a host at EL2
 * can walk the EL2-regime tables natively; their entries are tagged for EL2,
 * which a vmalle1 does not reach, so that host retires them too. A host at
 * EL1 cannot. An NV guest never uses them as an EL2 regime: its vEL2
 * translation is exported in EL1 form (arm64_stage1_export_nv: TCR_EL1,
 * EPD1, TTBR0_EL1) and runs in the EL1&0 regime under the guest's VMID, so
 * the hold's VMID retirement (tlbi vmalls12e1is with that VMID in VTTBR_EL2,
 * all stage 1 and 2 EL1&0 entries of the VMID) covers it. */
static void flush_translation(efi_arm64_cpu_state*state){
	arch_flush_tlb_all();
	if(efi_arm64_translation_level(state)!=ARM64_STAGE1_EL2||arm_read_current_el().EL!=2)return;
	__asm__ volatile("dsb ishst\n\ttlbi alle2is\n\tdsb ish\n\tisb":::"memory");
	state->el2_tlb_flushes++;
}

/* Changing a live entry's memory type, output address or block/table shape
 * needs break-before-make: invalid, TLBs invalidated, then the new entry.
 * Permission-only changes are written in place. Before the first live entry
 * changes, a guest VM running these tables is kept out and its translations
 * retired, until the rebuild is published and the host TLBs invalidated:
 * no vCPU walks a broken entry or keeps an old one across the change. */
static void replace_entry(efi_arm64_cpu_state*state,uint64_t*entry,uint64_t old,uint64_t value){
	if(value==old)return;
	/* virt_vm_invalidate_start() never sleeps: it stops admission, kicks
	 * running vCPUs and retires the VM's hardware translations. */
	if((old&EFI_ARM64_TABLE_VALID)&&state->guest_vm&&!state->guests_held){
		(void)virt_vm_invalidate_start(state->guest_vm);
		state->guests_held=true;
	}
	if((old&EFI_ARM64_TABLE_VALID)&&(value&EFI_ARM64_TABLE_VALID)&&
		((old^value)&(EFI_ARM64_TABLE_ATTRINDX|EFI_ARM64_TABLE_ADDRESS|EFI_ARM64_TABLE_NEXT))){
		__atomic_store_n(entry,0,__ATOMIC_RELEASE);
		mem_barrier();
		flush_translation(state);
	}
	__atomic_store_n(entry,value,__ATOMIC_RELEASE);
	/* Any other change of a live entry (permissions, removal) is retired
	 * by one invalidation once the whole rebuild is published. */
	if(old&EFI_ARM64_TABLE_VALID)state->tlb_stale=true;
}

static int sync_table(efi_arm64_cpu_state*state,uint64_t physical,unsigned level,uint64_t prefix,identity_cursor*cursor){
	/* Retained branches are visited even after their last VMA disappears.
	 * One ordered pass clears holes, fills old empty leaves and creates branches. */
	uint64_t*table=efi_arm64_table_pointer(state,physical);
	if(!table)return EFAULT;
	unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
	for(unsigned index=0;index<EFI_ARM64_TABLE_ENTRIES;index++){
		uint64_t address=prefix|((uint64_t)index<<shift);
		vm_area*area=next_area(cursor,address);
		uint64_t descriptor=__atomic_load_n(table+index,__ATOMIC_ACQUIRE);
		bool table_entry=(descriptor&EFI_ARM64_TABLE_VALID)&&(descriptor&EFI_ARM64_TABLE_NEXT);
		bool device=device_overlaps(state,address,shift);
		if(level==BLOCK_LEVEL&&!table_entry){
			if(covers(area,address,shift)&&!device&&!cache_hinted(state,address,shift)){
				uint64_t value=leaf_value(state,area,cursor->prot,address)&~EFI_ARM64_TABLE_NEXT;
				replace_entry(state,table+index,descriptor,value);
				continue;
			}
			if((!area||area->start>=address+(UINT64_C(1)<<shift))&&!device){
				replace_entry(state,table+index,descriptor,0);
				continue;
			}
			/* Partly mapped: fill a fresh table before it replaces any block. */
			uint64_t child=efi_arm64_table_allocate(state);
			if(!child)return ENOSPC;
			int error=sync_table(state,child,level+1,address,cursor);
			if(error)return error;
			mem_barrier();
			replace_entry(state,table+index,descriptor,child|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT);
			continue;
		}
		if(level<3){
			if(!(descriptor&EFI_ARM64_TABLE_VALID)){
				if((!area||area->start>=address+(UINT64_C(1)<<shift))&&!device)continue;
				uint64_t child=efi_arm64_table_allocate(state);
				if(!child)return ENOSPC;
				mem_barrier();
				descriptor=child|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT;
				__atomic_store_n(table+index,descriptor,__ATOMIC_RELEASE);
			}
			if(!(descriptor&EFI_ARM64_TABLE_NEXT))return EFAULT;
			int error=sync_table(state,descriptor&EFI_ARM64_TABLE_ADDRESS,level+1,address,cursor);
			if(error)return error;
		}else{
			uint64_t value=device?device_leaf(address):leaf_value(state,area,cursor->prot,address);
			replace_entry(state,table+index,descriptor,value);
		}
	}
	return 0;
}

int efi_arm64_table_refresh(efi_arm64_cpu_state*state){
	for(;;){
		if(!state->root){
			if(!state->chunks){
				int error=efi_arm64_table_grow(state);
				if(error)return error;
			}
			state->root=efi_arm64_table_allocate(state);
			if(!state->root)return ENOMEM;
		}
		/* Looked up before the domain lock, which the lookup takes. */
		state->guest_vm=efi_el1_firmware_vm(state->domain);
		mutex_lock_uninterruptible(&state->domain->lock);
		if(state->domain->state!=EFI_DOMAIN_LIVE){
			mutex_unlock(&state->domain->lock);
			return ECANCELED;
		}
		uint64_t generation=state->domain->memory_generation,physical;
		/* The physical map may have changed since a window was added: one
		 * that now overlaps RAM or reserved memory is dropped. Validation
		 * reads the map piecewise, so it repeats until no change raced it. */
		while((physical=mm_phy_map_generation())!=state->device_map_generation){
			/* Each window is checked against one locked snapshot of the map
			 * and its generation. Only when every check saw the same
			 * generation is it recorded: a change that raced a check (or
			 * whose bump the unlocked hint above missed) makes it repeat. */
			bool settled=true;
			for(unsigned i=0;i<state->device_window_count;){
				uint64_t checked;
				bool valid=efi_arm64_device_window_valid(&state->device_windows[i],&checked);
				if(checked!=physical){
					physical=checked;
					settled=i==0;
				}
				if(valid){
					i++;
					continue;
				}
				log_warn("EFI device window %#llx+%#llx no longer MMIO; unmapped",
					(unsigned long long)state->device_windows[i].base,(unsigned long long)state->device_windows[i].size);
				state->device_windows[i]=state->device_windows[--state->device_window_count];
				/* Until a rebuild succeeds, no refresh may skip it. */
				state->mapping_generation=~generation;
			}
			if(settled)state->device_map_generation=physical;
		}
		uint64_t cache=__atomic_load_n(&state->domain->cache_generation,__ATOMIC_ACQUIRE);
		if(generation==state->mapping_generation&&cache==state->mapping_cache_generation){
			mutex_unlock(&state->domain->lock);
			return 0;
		}
		spinlock_lock(&state->domain->mm->lock);
		size_t needed=0;
		int error=missing_tables(state,&needed);
		if(!error&&needed>state->table_available){
			/* New chunks add their own identity VMAs. Recapture after growing
			 * the complete current deficit, before publishing any new leaves. */
			needed-=state->table_available;
			spinlock_unlock(&state->domain->mm->lock);
			mutex_unlock(&state->domain->lock);
			while(needed){
				if((error=efi_arm64_table_grow(state)))return error;
				needed-=MIN(needed,EFI_ARM64_TABLE_CHUNK_PAGES);
			}
			continue;
		}
		identity_cursor cursor={.state=state,.next=list_first(state->domain->mm->areas)};
		if(!error)error=sync_table(state,state->root,0,0,&cursor);
		spinlock_unlock(&state->domain->mm->lock);
		if(!error){
			state->mapping_generation=generation;
			state->mapping_cache_generation=cache;
			uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
			arm64_stage1_invalidate(&state->translation);
			spinlock_unlock_irqrestore(&state->translation_lock,flags);
		}
		/* Even a partial rebuild may have changed live entries. */
		mem_barrier();
		if(state->tlb_stale){
			flush_translation(state);
			state->tlb_stale=false;
		}
		if(state->guests_held){
			virt_vm_invalidate_end(state->guest_vm);
			state->guests_held=false;
		}
		mutex_unlock(&state->domain->lock);
		if(error!=ENOSPC)return error;
		/* Allocate outside both the VMA spinlock and the domain mutex. Existing
		 * tables keep their addresses; a new chunk supplies only new children. */
		if((error=efi_arm64_table_grow(state)))return error;
	}
}

bool efi_arm64_cpu_peek_leaf(efi_domain*domain,arm64_stage1_level level,uint64_t address,uint64_t*descriptor){
	bool found=false;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,level);
	if(state){
		mutex_lock_uninterruptible(&state->lock);
		uint64_t*table=state->root?efi_arm64_table_pointer(state,state->root):NULL;
		for(unsigned depth=0;table&&depth<=3;depth++){
			unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-depth);
			uint64_t entry=__atomic_load_n(table+((address>>shift)&(EFI_ARM64_TABLE_ENTRIES-1)),__ATOMIC_ACQUIRE);
			if(!(entry&EFI_ARM64_TABLE_VALID))break;
			if(depth==3||!(entry&EFI_ARM64_TABLE_NEXT)){
				*descriptor=entry;
				found=true;
				break;
			}
			table=efi_arm64_table_pointer(state,entry&EFI_ARM64_TABLE_ADDRESS);
		}
		mutex_unlock(&state->lock);
	}
	mutex_unlock(&domain->lifecycle_lock);
	return found;
}
