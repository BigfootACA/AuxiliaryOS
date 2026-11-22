/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mmu-private.h"
#include<kernel/soc/cpu.h>
#include<arch/arm64/mmu-upper.h>

static uint8_t noabort[CPU_MAX_COUNT];

void arm64_mmu_note_cpu(void){
	cpu*c=cpu_get_current();
	uint64_t mmfr2;
	asm volatile("mrs %0, id_aa64mmfr2_el1":"=r"(mmfr2));
	/* BBM=2 alone permits conflict aborts. BBM=3 is the architectural
	 * no-abort guarantee (formerly Linux's BBML2_NOABORT MIDR allow-list).
	 * Unlisted older implementations conservatively keep page mappings. */
	unsigned bbm=(mmfr2>>52)&15U;
	if(c&&c->index<CPU_MAX_COUNT)
		__atomic_store_n(&noabort[c->index],bbm>=3&&bbm<15?2:1,__ATOMIC_RELEASE);
}

bool arm64_mmu_kernel_live(void)
{
	unsigned int running = 0;

	for (unsigned int index = 0; index < CPU_MAX_COUNT; index++) {
		cpu *processor = cpus_virt_map[index];
		cpu_status status;

		if (!processor)
			continue;
		status = __atomic_load_n(&processor->status, __ATOMIC_ACQUIRE);
		if (status != CPU_RUNNING && status != CPU_STARTING)
			continue;
		if (++running > 1)
			return true;
	}
	return false;
}

#ifdef CONFIG_SELFTEST
static struct{
	mmu_table*root;
	task*owner;
	int supported;
}feature_test;

void arm64_mmu_test_bbml2(mmu_table*root,int supported){
	__atomic_store_n(&feature_test.root,NULL,__ATOMIC_RELEASE);
	feature_test.owner=task_current();
	feature_test.supported=supported;
	__atomic_store_n(&feature_test.root,root,__ATOMIC_RELEASE);
}
#endif

bool arm64_mmu_has_bbml2(mmu_table*root){
	(void)root;
#ifdef CONFIG_SELFTEST
	if(root&&__atomic_load_n(&feature_test.root,__ATOMIC_ACQUIRE)==root&&feature_test.owner==task_current())return feature_test.supported>0;
#endif
	bool found=false;
	for(unsigned i=0;i<CPU_MAX_COUNT;i++)if(cpus_virt_map[i]){
		found=true;
		/* Include stopped/starting CPUs: never assume the boot CPU's
		 * capability holds on a heterogeneous system. */
		if(__atomic_load_n(&noabort[i],__ATOMIC_ACQUIRE)!=2)return false;
	}
	return found;
}

bool arm64_mmu_live_change_safe(table_desc old,table_desc next,uint8_t level,bool bbml2){
	if(!old.valid||!next.valid||old.value==next.value)return true;
	bool old_table=level<3&&old.type==TABLE_DESC_TABLE;
	bool next_table=level<3&&next.type==TABLE_DESC_TABLE;
	if(!old_table&&!next_table){
		if(old.block.contiguous||next.block.contiguous)return false;
		/* Same output, size and memory attributes; Linux's hardware
		 * permission mask, without DBM or software bits we do not use. */
		uint64_t mask=BIT(53)|BIT(7)|BIT(11);
		if(old.block.not_global&&!next.block.not_global)return false;
		return !((old.value^next.value)&~mask);
	}
	if(!bbml2||old_table==next_table||!level)return false;
	table_desc block=old_table?next:old;
	table_desc table=old_table?old:next;
	table_desc plain={.valid=true,.type=TABLE_DESC_TABLE,.page=table.page};
	if(block.block.contiguous||table.value!=plain.value)return false;
	mmu_table*child=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(table.page));
	if(!child||child==(void*)UINTN_MAX)return false;
	/* Granularity may change only while preserving every output page and
	 * its memory attributes. Permissions can change under the same mask. */
	for(unsigned i=0;i<ARRAYLEN(child->entry);i++){
		table_desc part=block;
		part.page+=ADDR_TO_PAGE(MMU_BLOCK_SIZE(level+1))*i;
		if(level+1==3)part.type=TABLE_DESC_BLOCK_L3;
		if(!child->entry[i].valid||!arm64_mmu_live_change_safe(
			old_table?child->entry[i]:part,old_table?part:child->entry[i],level+1,bbml2
		))return false;
	}
	return true;
}

/* Count the same mappings with every legal uniform subtree coalesced.
 * This is a measurement only; no live descriptor is modified. */
static size_t table_cost(mmu_table*table,unsigned level,size_t*actual,table_desc*summary){
	size_t coarse=1;
	bool uniform=level>=2;
	table_desc first={0};
	(*actual)++;
	for(unsigned i=0;i<ARRAYLEN(table->entry);i++){
		table_desc desc=table->entry[i];
		if(desc.valid&&level<3&&desc.type==TABLE_DESC_TABLE){
			mmu_table*child=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc.page));
			coarse+=table_cost(child,level+1,actual,&desc);
		}
		if(!i){
			first=desc;
			if(!first.valid||ADDR_FROM_PAGE(first.page)%MMU_BLOCK_SIZE(level-1))uniform=false;
		}
		table_desc want=first;
		want.page+=ADDR_TO_PAGE(MMU_BLOCK_SIZE(level))*i;
		if(!desc.valid||(level<3&&desc.type==TABLE_DESC_TABLE)||desc.value!=want.value)uniform=false;
	}
	*summary=(table_desc){0};
	if(!uniform)return coarse;
	first.type=TABLE_DESC_BLOCK;
	*summary=first;
	return 0;
}

void arm64_mmu_log_table_cost(void){
	size_t actual=0,coarse;
	table_desc summary;
	uintn_t flags=spinlock_lock_irqsave(&arm64_kernel_mapping_lock);
	coarse=table_cost(arm64_mmu_kernel_root(),0,&actual,&summary);
	spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,flags);
	log_info("kernel page tables: %"FMT_S" bytes, block equivalent %"FMT_S" bytes, page cost %"FMT_S" bytes",
		(size_t)(actual*PAGE_SIZE),(size_t)(coarse*PAGE_SIZE),(size_t)((actual-coarse)*PAGE_SIZE));
}
