/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmu"
#include"mmu-private.h"
#include<kernel/soc/cpu.h>

typedef struct map_change{
	table_desc*slot;
	table_desc old,next;
	uint64_t address;
	uint8_t level;
}map_change;

typedef struct map_journal{
	struct map_journal*next;
	size_t count,capacity;
	map_change*entries;
}map_journal;

typedef struct map_plan{
	mmu_table*root;
	map_journal*first,*last;
	map_journal initial;
	map_change entries[8];
	bool live,pages,bbml2;
#ifdef CONFIG_SELFTEST
	unsigned allocations,publications;
	unsigned fail_alloc,fail_publish;
#endif
}map_plan;

#ifdef CONFIG_SELFTEST
static struct{
	mmu_table*root;
	task*owner;
	unsigned alloc,publish;
}map_faults;

void arm64_mmu_map_fail(mmu_table*root,unsigned alloc,unsigned publish){
	__atomic_store_n(&map_faults.root,NULL,__ATOMIC_RELEASE);
	map_faults.owner=task_current();
	map_faults.alloc=alloc;
	map_faults.publish=publish;
	__atomic_store_n(&map_faults.root,root,__ATOMIC_RELEASE);
}

static mmu_table*map_overwrites;

void arm64_mmu_map_expect_overwrite(mmu_table*root){
	__atomic_store_n(&map_overwrites,root,__ATOMIC_RELEASE);
}
#endif

/*
 * Whether next would take the place of another page of a process. Whoever counts on
 * the old one being let go of says so; otherwise it would never be freed.
 */
static bool overwrites(mmu_table*root,table_desc old,table_desc next,const table_desc*template,uint64_t address){
	if(!old.valid||!old.block.not_global||!next.block.not_global||old.page==next.page)return false;
	if(template->block.replace||address>>63)return false;
#ifdef CONFIG_SELFTEST
	if(__atomic_load_n(&map_overwrites,__ATOMIC_ACQUIRE)==root)return true;
#else
	(void)root;
#endif
	WARN_ON(true);
	return true;
}

static mmu_table*plan_alloc(map_plan*plan){
	(void)plan;
#ifdef CONFIG_SELFTEST
	if(++plan->allocations==plan->fail_alloc)return NULL;
#endif
	return arm64_mmu_alloc_table_noreclaim();
}

/* Detached tables have never contributed to inventory or hardware walks. */
static void discard(table_desc desc,uint8_t level){
	if(!desc.valid||level>=3||desc.type!=TABLE_DESC_TABLE)return;
	mmu_table*table=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc.page));
	for(unsigned i=0;i<ARRAYLEN(table->entry);i++)discard(table->entry[i],level+1);
	mmu_free_tbl(table);
}

static void inventory(table_desc desc,uint8_t level,bool add){
	if(!desc.valid)return;
	if(level==3||desc.type!=TABLE_DESC_TABLE){
		arm64_mmu_inventory_leaf(desc,level,add);
		return;
	}
	mmu_table*table=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc.page));
	for(unsigned i=0;i<ARRAYLEN(table->entry);i++)inventory(table->entry[i],level+1,add);
}

static int remember(map_plan*plan,table_desc*slot,table_desc next,uint8_t level,uint64_t address){
	if(slot->value==next.value)return 0;
	if(plan->live&&!arm64_mmu_live_change_safe(*slot,next,level,plan->bbml2))return EBUSY;
	map_journal*journal=plan->last;
	if(journal->count==journal->capacity){
		journal=(void*)plan_alloc(plan);
		if(!journal)return ENOMEM;
		journal->entries=(void*)(journal+1);
		journal->capacity=(PAGE_SIZE-sizeof(*journal))/sizeof(map_change);
		plan->last->next=journal;
		plan->last=journal;
	}
	journal->entries[journal->count++]=(map_change){
		.slot=slot,.old=*slot,.next=next,.level=level,.address=address,
	};
	return 0;
}

static int stage(map_plan*plan,mmu_table*table,uint64_t*address,uint64_t*physical,
	size_t*length,table_desc*template,uint8_t level,bool detached
){
	size_t block=MMU_BLOCK_SIZE(level);
	unsigned index=virt_level_index((virt_addr_desc){.address=*address},level);
	table_desc*slot=&table->entry[index],next={.value=0};
	uint64_t base=*address&~((uint64_t)block-1);
	int error=0;
	bool existing=slot->valid&&slot->type==TABLE_DESC_BLOCK;
	if(level&&(!plan->pages||level==3||existing)&&*length>=block&&!(*address%block)&&!(*physical%block)){
		next=arm64_mmu_block_descriptor(level,*physical,template);
		if(level==3&&!detached&&overwrites(plan->root,*slot,next,template,base))return EEXIST;
		if(detached)slot->value=next.value;
		else error=remember(plan,slot,next,level,base);
		if(error)return error;
		*address+=block,*physical+=block,*length-=block;
		return 0;
	}
	if(level>=3)return ERANGE;
	bool owned=!slot->valid||slot->type==TABLE_DESC_BLOCK;
	if(plan->live&&slot->valid&&owned&&!plan->bbml2)return EBUSY;
	mmu_table*child=owned?plan_alloc(plan):(void*)mm_phys_to_virt(ADDR_FROM_PAGE(slot->page));
	if(!child||child==(void*)UINTN_MAX)return owned?ENOMEM:EFAULT;
	if(owned&&slot->valid){
		for(unsigned i=0;i<ARRAYLEN(child->entry);i++){
			child->entry[i]=*slot;
			child->entry[i].page+=ADDR_TO_PAGE(MMU_BLOCK_SIZE(level+1))*i;
			if(level+1==3)child->entry[i].type=TABLE_DESC_BLOCK_L3;
		}
	}
	while(*length&&virt_level_index((virt_addr_desc){.address=*address},level)==index){
		error=stage(plan,child,address,physical,length,template,level+1,detached||owned);
		if(error)break;
	}
	if(!owned)return error;
	if(!error){
#ifdef CONFIG_SELFTEST
		if(++plan->publications==plan->fail_publish)error=EFAULT;
		else
#endif
		error=arm64_mmu_table_descriptor(child,&next);
	}
	if(!error){
		cache_wb_data(child,sizeof(*child));
		if(detached)slot->value=next.value;
		else error=remember(plan,slot,next,level,base);
	}
	if(error){
		for(unsigned i=0;i<ARRAYLEN(child->entry);i++)discard(child->entry[i],level+1);
		mmu_free_tbl(child);
	}
	return error;
}

int arm64_mmu_map_atomic(mmu_table*root,uint64_t address,uint64_t physical,
	size_t length,table_desc*template,bool live
){
	map_plan plan={0};
	int error=0;
	if(!root)return EINVAL;
	plan.root=root;
	plan.live=live;
	plan.bbml2=arm64_mmu_has_bbml2(root);
	/* Unpublished TTBR1 mappings need the same granularity as later
	 * updates. This includes the image built before MMU enable. */
	plan.pages=(live||(address>>63))&&!plan.bbml2;
	plan.initial.entries=plan.entries;
	plan.initial.capacity=ARRAYLEN(plan.entries);
	plan.first=plan.last=&plan.initial;
#ifdef CONFIG_SELFTEST
	if(__atomic_load_n(&map_faults.root,__ATOMIC_ACQUIRE)==root&&map_faults.owner==task_current()){
		plan.fail_alloc=map_faults.alloc;
		plan.fail_publish=map_faults.publish;
	}
#endif
	while(length&&!error)error=stage(&plan,root,&address,&physical,&length,template,0,false);
	/* All allocation, address resolution and live-change checks precede
	 * publication. A live slot never passes through an invalid descriptor. */
	if(!error)for(map_journal*j=plan.first;j;j=j->next)for(unsigned i=0;i<j->count;i++){
		map_change*change=&j->entries[i];
		arm64_mmu_replace_descriptor(change->slot,change->level,change->next,live);
	}
	if(!error)for(map_journal*j=plan.first;j;j=j->next)for(unsigned i=0;i<j->count;i++){
		map_change*change=&j->entries[i];
		inventory(change->next,change->level,true);
		inventory(change->old,change->level,false);
	}
	while(plan.first){
		map_journal*j=plan.first;
		plan.first=j->next;
		for(unsigned i=0;i<j->count;i++){
			map_change*change=&j->entries[i];
			discard(error?change->next:change->old,change->level);
		}
		if(j!=&plan.initial)mmu_free_tbl((void*)j);
	}
	return error;
}
