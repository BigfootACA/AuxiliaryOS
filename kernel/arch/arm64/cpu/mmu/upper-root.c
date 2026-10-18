/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mmu-private.h"
#include<arch/arm64/mmu-upper.h>
#include<avltree.h>

#define UPPER_KERNEL_NO_EL0 (UINT64_C(1)<<61)
#define UPPER_ROOT_ENTRIES 512U
#define UPPER_ROOT_INDEX_SHIFT 39U
#define UPPER_BRANCH_SHIFT (PAGE_SIZE_BITS+9U)
#define UPPER_WORD_BITS 64U

typedef struct upper_branch{
	avl_node index;
	list pending;
	uint64_t prefix;
	uint64_t pages[UPPER_ROOT_ENTRIES/UPPER_WORD_BITS];
	bool queued;
}upper_branch;

struct arm64_mmu_upper_space{
	arm64_mmu_upper_space*next;
	mmu_table*lower;
	mmu_table*root;
	uint64_t owned[UPPER_ROOT_ENTRIES/64];
	avl_root branches;
	list_queue pending;
};

static arm64_mmu_upper_space*upper_spaces;

mmu_table*arm64_mmu_kernel_root(void){
	uintn_t address=(uintn_t)mmu_virtual_table;
	if(!address)return arm_get_mmu_table_el1(1);
	if(address<=PHY_ADDR_MAX)address=mm_phys_to_virt(address);
	return address==UINTN_MAX?NULL:(mmu_table*)address;
}

static unsigned root_index(uint64_t address){
	return (unsigned)(address>>UPPER_ROOT_INDEX_SHIFT)&(UPPER_ROOT_ENTRIES-1);
}

static bool kernel_index(unsigned index){
	return index==root_index(VIRT_KERNEL_START)||index==root_index(VIRT_VMALLOC_START)||
		(index>=root_index(VIRT_MEMORY_START)&&index<=root_index(VIRT_MEMORY_END-1));
}

/* Mapping preflight can fail after reserving metadata. These bits are a
 * conservative set of possible leaves, never a claim that a PTE is valid.
 * The mapping lock covers lookup, publication, invalidation and reuse. */
static upper_branch*find_branch_locked(arm64_mmu_upper_space*space,uint64_t prefix){
	avl_node**link=&space->branches.node,*parent=NULL;
	while(*link){
		parent=*link;
		upper_branch*branch=container_of(parent,upper_branch,index);
		if(prefix==branch->prefix)return branch;
		link=prefix<branch->prefix?&parent->left:&parent->right;
	}
	upper_branch*branch=mm_slab_alloc_flags(sizeof(*branch),0);
	if(!branch)return NULL;
	memzero(branch,sizeof(*branch));
	branch->prefix=prefix;
	avl_insert(&space->branches,&branch->index,parent,link);
	return branch;
}

static int mark_pages_locked(arm64_mmu_upper_space*space,uint64_t address,size_t size){
	uint64_t last_address=address+size-1;
	uint64_t first=address>>UPPER_BRANCH_SHIFT,last=last_address>>UPPER_BRANCH_SHIFT;
	for(uint64_t key=first;;key++){
		upper_branch*branch=find_branch_locked(space,key<<UPPER_BRANCH_SHIFT);
		if(!branch)return ENOMEM;
		unsigned low=key==first?(address>>PAGE_SIZE_BITS)&(UPPER_ROOT_ENTRIES-1):0;
		unsigned high=key==last?(last_address>>PAGE_SIZE_BITS)&(UPPER_ROOT_ENTRIES-1):UPPER_ROOT_ENTRIES-1;
		for(unsigned word=low/UPPER_WORD_BITS;word<=high/UPPER_WORD_BITS;word++){
			unsigned begin=word==low/UPPER_WORD_BITS?low%UPPER_WORD_BITS:0;
			unsigned end=word==high/UPPER_WORD_BITS?high%UPPER_WORD_BITS:UPPER_WORD_BITS-1;
			uint64_t mask=end==UPPER_WORD_BITS-1?UINT64_MAX:(UINT64_C(1)<<(end+1))-1;
			branch->pages[word]|=mask&(UINT64_MAX<<begin);
		}
		if(!branch->queued){
			list_queue_push(&space->pending,&branch->pending);
			branch->queued=true;
		}
		if(key==last)break;
	}
	return 0;
}

static void release_branches_locked(arm64_mmu_upper_space*space){
	space->pending=(list_queue)list_queue_initiator;
	while(space->branches.node){
		upper_branch*branch=container_of(space->branches.node,upper_branch,index);
		avl_erase(&space->branches,&branch->index);
		mm_slab_free(branch);
	}
}

bool arm64_mmu_upper_address(uint64_t address,size_t size){
	if(!size||size-1>UINT64_MAX-address||(address>>48)!=UINT16_MAX)return false;
	unsigned first=root_index(address),last=root_index(address+size-1);
	for(unsigned index=first;index<=last;index++)if(kernel_index(index))return false;
	return true;
}

static uint64_t kernel_entry(table_desc entry){
	/* Shared kernel subtrees must remain inaccessible to EL0 even if a
	 * future kernel leaf accidentally carries an unprivileged AP bit. */
	return entry.valid?entry.value|UPPER_KERNEL_NO_EL0:0;
}

bool arm64_mmu_upper_is_private(mmu_table*root){
	if(!__atomic_load_n(&upper_spaces,__ATOMIC_ACQUIRE))return false;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	bool found=false;
	for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next)if(space->root==root)found=true;
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return found;
}

mmu_table*arm64_mmu_upper_root_for(mmu_table*lower){
	mmu_table*root=arm64_mmu_kernel_root();
	if(!__atomic_load_n(&upper_spaces,__ATOMIC_ACQUIRE))return root;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next)if(space->lower==lower){
		root=space->root;
		break;
	}
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return root;
}

arm64_mmu_upper_space*arm64_mmu_upper_create(mmu_table*lower){
	if(!lower){
		errno=EINVAL;
		return NULL;
	}
	if(arm_read_tcr_el1().r.l.T1SZ!=16||arm_read_tcr_el1().r.l.TG1!=TCR_TG1_4KB){
		errno=ENOTSUP;
		return NULL;
	}
	arm64_mmu_upper_space*space=mm_slab_alloc_flags(sizeof(*space),0);
	if(!space)return NULL;
	memzero(space,sizeof(*space));
	space->lower=lower;
	space->root=arm64_mmu_alloc_table_noreclaim();
	if(!space->root){
		mm_slab_free(space);
		return NULL;
	}
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	int error=0;
	mmu_table*kernel=arm64_mmu_kernel_root();
	if(!kernel)error=ENODEV;
	for(arm64_mmu_upper_space*old=upper_spaces;old;old=old->next)if(old->lower==lower)error=EEXIST;
	if(!error){
		for(unsigned index=0;index<UPPER_ROOT_ENTRIES;index++)space->root->entry[index].value=kernel_entry(kernel->entry[index]);
		cache_wb_data(space->root,sizeof(*space->root));
		space->next=upper_spaces;
		__atomic_store_n(&upper_spaces,space,__ATOMIC_RELEASE);
	}
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	if(error){
		mmu_free_tbl(space->root);
		mm_slab_free(space);
		errno=error;
		return NULL;
	}
	return space;
}

int arm64_mmu_upper_mapping_check_locked(mmu_table*root,uint64_t address,size_t size){
	unsigned first=root_index(address),last=root_index(address+size-1);
	mmu_table*kernel=arm64_mmu_kernel_root();
	if(root==kernel){
		for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next)
			for(unsigned index=first;index<=last;index++)if(space->owned[index/64]&(UINT64_C(1)<<(index%64)))return EBUSY;
		return 0;
	}
	for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next)if(space->root==root){
		if(!arm64_mmu_upper_address(address,size))return ENOTSUP;
		for(unsigned index=first;index<=last;index++)if(kernel->entry[index].valid)return ENOTSUP;
		uint8_t level=0;
		table_desc*entry=mmu_lookup_map_in(root,address,&level);
		if(entry&&entry->valid)return EEXIST;
		int error=mark_pages_locked(space,address,size);
		if(error)return error;
		for(unsigned index=first;index<=last;index++)space->owned[index/64]|=UINT64_C(1)<<(index%64);
		return 0;
	}
	return 0;
}

int arm64_mmu_upper_unmapping_check_locked(mmu_table*root,uint64_t address,size_t size){
	for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next)if(space->root==root){
		if(!arm64_mmu_upper_address(address,size))return ENOTSUP;
		unsigned first=root_index(address),last=root_index(address+size-1);
		for(unsigned index=first;index<=last;index++)if(!(space->owned[index/64]&(UINT64_C(1)<<(index%64))))return ENOENT;
		return 0;
	}
	return 0;
}

void arm64_mmu_upper_slot_changed_locked(table_desc*slot){
	mmu_table*kernel=arm64_mmu_kernel_root();
	if(!kernel)return;
	uintn_t offset=(uintn_t)slot-(uintn_t)kernel;
	if(offset>=sizeof(*kernel)||offset%sizeof(table_desc))return;
	unsigned index=(unsigned)(offset/sizeof(table_desc));
	for(arm64_mmu_upper_space*space=upper_spaces;space;space=space->next){
		space->root->entry[index].value=kernel_entry(*slot);
		cache_wb_data(space->root->entry+index,sizeof(table_desc));
	}
}

int arm64_mmu_upper_map_page(arm64_mmu_upper_space*space,uint64_t virtual,uint64_t physical,mem_type type,memory_map_flags flags){
	if(!space||!arm64_mmu_upper_address(virtual,PAGE_SIZE))return ENOTSUP;
	int error=mmu_map_virt_to_phy(space->root,virtual,physical,PAGE_SIZE,type,flags);
	if(error){
		uintn_t irq_flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
		unsigned index=root_index(virtual);
		if(!space->root->entry[index].valid)space->owned[index/64]&=~(UINT64_C(1)<<(index%64));
		spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,irq_flags);
	}
	return error;
}

int arm64_mmu_upper_unmap_page(arm64_mmu_upper_space*space,uint64_t virtual){
	if(!space||!arm64_mmu_upper_address(virtual,PAGE_SIZE))return EINVAL;
	int error=mmu_unmap_virt(space->root,virtual,PAGE_SIZE);
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	unsigned index=root_index(virtual);
	if(!space->root->entry[index].valid)space->owned[index/64]&=~(UINT64_C(1)<<(index%64));
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return error;
}

static void clear_owned_locked(arm64_mmu_upper_space*space){
	mm_inventory_update_begin();
	for(unsigned index=0;index<UPPER_ROOT_ENTRIES;index++){
		uint64_t bit=UINT64_C(1)<<(index%64);
		if(!(space->owned[index/64]&bit))continue;
		table_desc old=space->root->entry[index];
		space->root->entry[index].value=0;
		mem_barrier();
		cache_wb_data(space->root->entry+index,sizeof(table_desc));
		/* Complete retirement before any unreachable table or physical
		 * backing can be reused, including by another active CPU. */
		arm_inv_tlb_el1();
		arm64_mmu_free_retired_subtree(old,MMU_ROOT_LEVEL);
		space->owned[index/64]&=~bit;
	}
	release_branches_locked(space);
	mm_inventory_update_end();
}

static bool invalidate_branch_locked(arm64_mmu_upper_space*space,upper_branch*branch){
	unsigned root_slot=root_index(branch->prefix);
	/* A cancelled map can leave marks after its reservation was released.
	 * Kernel publication may since have filled that shared root slot. */
	if(!(space->owned[root_slot/64]&(UINT64_C(1)<<(root_slot%64))))return false;
	mmu_table*table=space->root;
	for(unsigned level=MMU_ROOT_LEVEL;level<3;level++){
		unsigned shift=PAGE_SIZE_BITS+9U*(3U-level);
		unsigned index=(branch->prefix>>shift)&(UPPER_ROOT_ENTRIES-1);
		table_desc*entry=table->entry+index;
		if(!entry->valid)return false;
		if(entry->type!=TABLE_DESC_TABLE){
			mmu_free_item_rec(entry,level);
			return true;
		}
		table=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(entry->page));
	}
	/* Ordinary unmap can free or replace tables. Resolve their current
	 * addresses above instead of retaining pointers into old table backing. */
	bool changed=false;
	for(unsigned word=0;word<ARRAY_SIZE(branch->pages);word++){
		uint64_t bits=branch->pages[word];
		while(bits){
			unsigned bit=__builtin_ctzll(bits);
			bits&=bits-1;
			table_desc*entry=table->entry+word*UPPER_WORD_BITS+bit;
			if(!entry->valid)continue;
			mmu_clear_page_leaf_deferred(entry);
			changed=true;
		}
	}
	return changed;
}

int arm64_mmu_upper_invalidate(arm64_mmu_upper_space*space){
	if(!space)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	mm_inventory_update_begin();
	bool changed=false;
	list*node;
	while((node=list_queue_pop(&space->pending))){
		upper_branch*branch=container_of(node,upper_branch,pending);
		changed|=invalidate_branch_locked(space,branch);
		memzero(branch->pages,sizeof(branch->pages));
		branch->queued=false;
	}
	if(changed)arm_inv_tlb_el1();
	mm_inventory_update_end();
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return 0;
}

int arm64_mmu_upper_clear(arm64_mmu_upper_space*space){
	if(!space)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	clear_owned_locked(space);
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	return 0;
}

void arm64_mmu_upper_destroy(arm64_mmu_upper_space*space){
	if(!space)return;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	if(arm_get_mmu_table_el1(1)==space->root)arm_set_mmu_table1_el1(arm64_mmu_kernel_root());
	/* Retire outstanding walks even when this root owns no guest subtree. */
	arm_inv_tlb_el1();
	arm64_mmu_upper_space**at=&upper_spaces;
	while(*at&&*at!=space)at=&(*at)->next;
	if(at==&upper_spaces)__atomic_store_n(&upper_spaces,space->next,__ATOMIC_RELEASE);
	else if(*at)*at=space->next;
	clear_owned_locked(space);
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	mmu_free_tbl(space->root);
	mm_slab_free(space);
}
