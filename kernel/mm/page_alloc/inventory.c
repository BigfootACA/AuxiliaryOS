/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"page-allocator-private.h"
#include<kernel/mm/inventory.h>
#include<kernel/mm/inventory-capture.h>

REGISTER_MM_INVENTORY_LOCK(page,&page_lock);
REGISTER_MM_INVENTORY_LOCK(refcount,&refcount_lock);

static uint64_t inventory_version=1;
static unsigned inventory_writers;

void mm_inventory_write_begin(void){
	__atomic_add_fetch(&inventory_writers,1,__ATOMIC_SEQ_CST);
	__atomic_add_fetch(&inventory_version,1,__ATOMIC_SEQ_CST);
}

void mm_inventory_write_end(void){
	__atomic_add_fetch(&inventory_version,1,__ATOMIC_SEQ_CST);
	__atomic_sub_fetch(&inventory_writers,1,__ATOMIC_SEQ_CST);
}

uint64_t mm_inventory_version(void){
	return __atomic_load_n(&inventory_version,__ATOMIC_SEQ_CST);
}

bool mm_inventory_read_begin(uint64_t*version){
	if(!version)return false;
	*version=mm_inventory_version();
	return !__atomic_load_n(&inventory_writers,__ATOMIC_SEQ_CST)&&*version==mm_inventory_version();
}

bool mm_inventory_snapshot_valid(uint64_t version){
	return !__atomic_load_n(&inventory_writers,__ATOMIC_SEQ_CST)&&version==mm_inventory_version();
}

void mm_inventory_user_mapping(uintn_t physical,size_t size,bool executable,bool add){
	bool bad=false;
	if(!size||physical%PAGE_SIZE||size%PAGE_SIZE)return;
	mm_inventory_write_begin();
	uintn_t irq_flags=spinlock_lock_irqsave(&refcount_lock);
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		page*p=mm_pfn_to_page_any((physical+offset)>>PAGE_SIZE_BITS);
		if(!p||!(p->properties&PAGE_PROP_MANAGED))continue;
		if(add){
			if(p->user_mappings==UINT32_MAX||(executable&&p->user_executable_mappings==UINT32_MAX)){
				bad=true;
				continue;
			}
			p->user_mappings++;
			if(executable)p->user_executable_mappings++;
		}else{
			if(!p->user_mappings||(executable&&!p->user_executable_mappings)){
				bad=true;
				continue;
			}
			p->user_mappings--;
			if(executable)p->user_executable_mappings--;
		}
	}
	spinlock_unlock_irqrestore(&refcount_lock,irq_flags);
	mm_inventory_write_end();
	WARN_ON(bad);
}

void mm_inventory_page_uses_locked(uintn_t physical,mm_physical_use*uses,size_t count){
	if(!uses||physical%PAGE_SIZE)return;
	for(size_t i=0;i<count;i++){
		page*p=mm_pfn_to_page_any((physical>>PAGE_SIZE_BITS)+i);
		if(!p||!(p->properties&PAGE_PROP_MANAGED))uses[i]=MM_PHYSICAL_UNMANAGED;
		else if(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))uses[i]=MM_PHYSICAL_FREE;
		else if(p->user_executable_mappings)uses[i]=MM_PHYSICAL_USER_CODE;
		else if(p->user_mappings)uses[i]=p->kernel_executable_mappings?MM_PHYSICAL_USER_DATA_KERNEL_CODE:MM_PHYSICAL_USER_DATA;
		else if(p->kernel_executable_mappings)uses[i]=MM_PHYSICAL_KERNEL_CODE;
		else uses[i]=MM_PHYSICAL_KERNEL;
	}
}

void mm_inventory_page_uses(uintn_t physical,mm_physical_use*uses,size_t count){
	uintn_t irq_flags=spinlock_lock_irqsave(&page_lock);
	spinlock_lock(&refcount_lock);
	mm_inventory_page_uses_locked(physical,uses,count);
	spinlock_unlock(&refcount_lock);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
}

void mm_inventory_privileged_mapping(uintn_t physical,size_t size,bool add){
	bool bad=false;
	if(!size||physical%PAGE_SIZE||size%PAGE_SIZE)return;
	mm_inventory_write_begin();
	uintn_t irq_flags=spinlock_lock_irqsave(&refcount_lock);
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		page*p=mm_pfn_to_page_any((physical+offset)>>PAGE_SIZE_BITS);
		if(!p||!(p->properties&PAGE_PROP_MANAGED))continue;
		if(add&&p->kernel_executable_mappings!=UINT32_MAX)p->kernel_executable_mappings++;
		else if(!add&&p->kernel_executable_mappings)p->kernel_executable_mappings--;
		else bad=true;
	}
	spinlock_unlock_irqrestore(&refcount_lock,irq_flags);
	mm_inventory_write_end();
	WARN_ON(bad);
}

weak_func bool mm_inventory_kernel_executable(uintn_t physical){
	(void)physical;
	return false;
}

weak_func size_t mm_inventory_kernel_execute_span(uintn_t physical,size_t size,bool*executable){
	if(!executable||!size||physical%PAGE_SIZE||size%PAGE_SIZE||physical>UINTN_MAX-size)return 0;
	*executable=mm_inventory_kernel_executable(physical);
	return PAGE_SIZE;
}

weak_func size_t mm_inventory_kernel_execute_span_locked(uintn_t physical,size_t size,bool*executable){
	return mm_inventory_kernel_execute_span(physical,size,executable);
}
