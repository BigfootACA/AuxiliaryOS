#define TAG "mmu"
#include"mmu-private.h"
#include<arch/arm64/mmu-upper.h>
#include <kernel/core/boot-trace.h>

static int expand_block(table_desc*desc,uint8_t level,uint64_t address,bool live){
	table_desc*item;
	uint8_t next_level=level+1;
	if(unlikely(!desc||level<=0||level>=3))RET(EINVAL);
	if(unlikely(!desc->valid||desc->type!=TABLE_DESC_BLOCK))RET(EBADF);
	if(live&&!arm64_mmu_has_bbml2(NULL))return EBUSY;
	mmu_table*next=arm64_mmu_alloc_table_noreclaim();
	if(WARN_WITH(!next,"Alloc mmu table failed"))RET(ENOMEM);
	size_t addend=ADDR_TO_PAGE(MMU_BLOCK_SIZE(next_level));
	for(size_t i=0;i<ARRAYLEN(next->entry);i++){
		item=&next->entry[i];
		item->value=desc->value;
		item->page+=addend*i;
		if(next_level==3)item->type=TABLE_DESC_BLOCK_L3;
	}
	int r=mmu_item_set_next_tbl(desc,level,next,address,live);
	if(r)mmu_free_tbl(next);
	return r;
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
	uint64_t mapped_phys;
	size_t mapped_len;
	if(unlikely(len<=0))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	mapped_phys=phys;
	mapped_len=len;
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1))RET(ERANGE);
	if(unlikely(virt%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely((uint64_t)len-1>UINT64_MAX-virt))RET(ERANGE);
	if(unlikely(phys%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely(phys>PHY_ADDR_MAX))RET(ERANGE);
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1-phys))RET(ERANGE);
	arm64_mmu_fill_block_flags(&template,type,flags);
	bool kernel=table&&(table==arm64_mmu_kernel_root()||arm64_mmu_upper_is_private(table));
	bool live = kernel && arm64_mmu_kernel_live();
	uintn_t irq_flags=kernel?spinlock_lock_irqsave(&arm64_kernel_mapping_lock):0;
	int r=kernel?arm64_mmu_upper_mapping_check_locked(table,virt,len):0;
	if(r){
		spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,irq_flags);
		return r;
	}
	bool physical=table==arm64_mmu_kernel_root();
	if(physical)mm_inventory_write_begin();
	else mm_inventory_update_begin();
	r = arm64_mmu_map_atomic(table, virt, phys, len, &template, live);
	if(physical)mm_inventory_write_end();
	else mm_inventory_update_end();
	if(kernel)spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,irq_flags);
	/* Include boot-trace mappings created before the kernel root is set. */
	if(!r&&
	   virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_END&&
	   virt-VIRT_MEMORY_START==mapped_phys)
		mm_phy_early_alias_record(mapped_phys,mapped_len);
	return r;
}

// the last-level table that covers virt, NULL when there is none
static mmu_table*last_level_table(mmu_table*table,uint64_t virt){
	virt_addr_desc va={.address=virt};
	for(uint8_t level=0;level<MMU_LAST_LEVEL;level++){
		table_desc desc=table->entry[virt_level_index(va,level)];
		if(!desc.valid||desc.type!=TABLE_DESC_TABLE)return NULL;
		table=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc.page));
		if(!table||table==(void*)UINTN_MAX)return NULL;
	}
	return table;
}

int mmu_map_pages(
	mmu_table*table,
	uint64_t virt,
	page*const*pages,
	size_t count,
	mem_type type,
	memory_map_flags flags
){
	table_desc template={.value=0};
	size_t first=0;
	if(unlikely(!table||!pages||!count||virt%PAGE_SIZE||virt>>63))RET(EINVAL);
	if(unlikely(type!=MEM_USER&&type!=MEM_USER_CODE))RET(EINVAL);
	uint16_t index=virt_level_index((virt_addr_desc){.address=virt},MMU_LAST_LEVEL);
	if(unlikely(count>ARRAYLEN(table->entry)-index))RET(ERANGE);
	if(unlikely(mmu_lookup_map_in(table,virt,NULL)))RET(EEXIST);
	mmu_table*last=last_level_table(table,virt);
	if(last){
		for(size_t i=1;i<count;i++)if(unlikely(last->entry[index+i].valid))RET(EEXIST);
	}else{
		// the first goes the usual way, which makes the tables too
		int r=mmu_map_virt_to_phy(table,virt,page_to_phys(pages[0]),PAGE_SIZE,type,flags);
		if(r)return r;
		if(count==1)return 0;
		last=last_level_table(table,virt);
		if(WARN_ON(!last))RET(EFAULT);
		first=1;
	}
	table_desc*item=&last->entry[index];
	arm64_mmu_fill_block_flags(&template,type,flags);
	mm_inventory_update_begin();
	for(size_t i=first;i<count;i++)
		item[i].value=arm64_mmu_block_descriptor(MMU_LAST_LEVEL,page_to_phys(pages[i]),&template).value;
	/*
	 * None of them was valid, so no TLB has one to break or flush: what is
	 * left is that every walker sees them, and that is done for all at once.
	 */
	cache_wb_data(&item[first],(count-first)*sizeof(*item));
	arm_ins_sync_barrier();
	for(size_t i=first;i<count;i++)arm64_mmu_inventory_leaf(item[i],MMU_LAST_LEVEL,true);
	mm_inventory_update_end();
	return 0;
}

static int unmap_level(
	mmu_table*table,
	virt_addr_desc*virt,
	size_t*len,
	uint8_t level,
	bool sparse,
	bool live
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
	if(unlikely(!desc->valid)){
		if(!sparse)RET(EFAULT);
		size_t span=MIN(*len,block-(virt->address&(block-1U)));
		*len-=span,virt->address+=span;
		RET(0);
	}
	if(desc->type==TABLE_DESC_TABLE&&level<3){
		mmu_table*next=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc->page));
		if(unlikely(!next||next==(void*)UINTN_MAX))RET(EFAULT);
		while((*len)>0&&virt_level_index(*virt,level)==index){
			r=unmap_level(next,virt,len,level+1,sparse,live);
			if(likely(r==0))continue;
			return r;
		}
		update=true;
		for(i=0;i<ARRAYLEN(next->entry);i++)
			if(next->entry[i].valid)update=false;
		if(update)mmu_free_item_rec(desc,level);
		cache_inv_data(table,sizeof(mmu_table));
		RET(0);
	}else if((block>*len||virt->address%block)&&level<3){
		r=expand_block(desc,level,virt->address,live);
		if(unlikely(r!=0))return r;
		return unmap_level(table,virt,len,level,sparse,live);
	}else if(likely((*len)>=block)){
		mmu_free_item_rec(desc,level);
		*len-=block,virt->address+=block;
		RET(0);
	}else RET(EFAULT);
}

static int unmap_range(
	mmu_table*table,
	uint64_t virt,
	size_t len,
	bool sparse
){
	virt_addr_desc va={.address=virt};
	if(unlikely(len<=0))RET(EINVAL);
	if(unlikely(len>SIZE_MAX-(PAGE_SIZE-1)))RET(ERANGE);
	len=round_up(len,PAGE_SIZE);
	if(unlikely(len>=PHY_ADDR_MAX))RET(ERANGE);
	if(unlikely(virt%PAGE_SIZE!=0))RET(EFAULT);
	if(unlikely((uint64_t)len-1>UINT64_MAX-virt))RET(ERANGE);
	bool kernel=table&&(table==arm64_mmu_kernel_root()||arm64_mmu_upper_is_private(table));
	bool live = kernel && arm64_mmu_kernel_live();
	uintn_t irq_flags=kernel?spinlock_lock_irqsave(&arm64_kernel_mapping_lock):0;
	int r=kernel?arm64_mmu_upper_unmapping_check_locked(table,virt,len):0;
	if(r){
		spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,irq_flags);
		return r;
	}
	bool physical=table==arm64_mmu_kernel_root();
	if(physical)mm_inventory_write_begin();
	else mm_inventory_update_begin();
	do
		r = unmap_level(table, &va, &len, 0, sparse, live);
	while (!r && len);
	if(physical)mm_inventory_write_end();
	else mm_inventory_update_end();
	if(kernel)spinlock_unlock_irqrestore(&arm64_kernel_mapping_lock,irq_flags);
	return r;
}

int mmu_unmap_virt(mmu_table*table,uint64_t virt,size_t len){
	return unmap_range(table,virt,len,false);
}

int mmu_unmap_virt_sparse(mmu_table*table,uint64_t virt,size_t len){
	return unmap_range(table,virt,len,true);
}

int mmu_early_init_table(void){
	int r;
	uintptr_t trace_base;
	size_t trace_size;
	mmu_table*root0,*root1;
	memory_map_flags flags={.num=MEM_FLAG_RWX};
	arch_set_boot_status(0x7521);
	if(arm_read_current_el().EL!=CURR_EL1&&!arm64_host_is_vhe())return -1;
	arch_set_boot_status(0x7522);
	arm_disable_mmu_cache_el1();
	arch_set_boot_status(0x7523);
	arm64_default_tcr=arm64_mmu_setup_tcr(PHY_ADDR_BITS);
	arch_set_boot_status(0x7524);
	arm64_default_mair=arm64_mmu_setup_mair();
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
	if (boot_trace_get_range(&trace_base, &trace_size)) {
		memory_map_flags trace_flags = {.num = MEM_FLAG_RW};

		r = mmu_map_virt_to_phy(root0, trace_base, trace_base, trace_size,
				      MEM_MMIO, trace_flags);
		if (r)
			return r;
		r = mmu_map_virt_to_phy(root1, VIRT_MEMORY_START + trace_base,
				      trace_base, trace_size, MEM_MMIO, trace_flags);
		if (r)
			return r;
	}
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
	if(arm_read_current_el().EL!=CURR_EL1&&!arm64_host_is_vhe())return -1;
	tcr=arm_read_tcr_el1();
	tcr.r.l.EPD0=true;
	arm_write_tcr_el1(tcr);
	arm_set_mmu_table0_el1(NULL);
	mem_barrier();
	return 0;
}
