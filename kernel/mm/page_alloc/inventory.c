/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"page-allocator-private.h"
#include<kernel/mm/inventory.h>
#include<kernel/mm/inventory-capture.h>

REGISTER_MM_INVENTORY_LOCK(page,&page_lock);
REGISTER_MM_INVENTORY_LOCK(refcount,&refcount_lock);

static uint64_t inventory_version=1;
static unsigned inventory_writers;
/* Bootstrap mappings precede readers and may run without cacheable RAM. */
static bool inventory_ready;

void mm_inventory_init(void)
{
	__atomic_store_n(&inventory_ready, true, __ATOMIC_RELEASE);
}

void mm_inventory_update_begin(void){
	if (!__atomic_load_n(&inventory_ready, __ATOMIC_RELAXED))
		return;
	__atomic_add_fetch(&inventory_writers,1,__ATOMIC_SEQ_CST);
}

void mm_inventory_update_end(void){
	if (!__atomic_load_n(&inventory_ready, __ATOMIC_RELAXED))
		return;
	__atomic_sub_fetch(&inventory_writers,1,__ATOMIC_SEQ_CST);
}

void mm_inventory_write_begin(void){
	if (!__atomic_load_n(&inventory_ready, __ATOMIC_RELAXED))
		return;
	mm_inventory_update_begin();
	__atomic_add_fetch(&inventory_version,1,__ATOMIC_SEQ_CST);
}

void mm_inventory_write_end(void){
	if (!__atomic_load_n(&inventory_ready, __ATOMIC_RELAXED))
		return;
	__atomic_add_fetch(&inventory_version,1,__ATOMIC_SEQ_CST);
	mm_inventory_update_end();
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

static mm_physical_use classify(page*p,uint32_t users,uint32_t user_code,uint32_t kernel_code){
	if(!p||!(p->properties&PAGE_PROP_MANAGED))return MM_PHYSICAL_UNMANAGED;
	if(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))return MM_PHYSICAL_FREE;
	if(user_code)return MM_PHYSICAL_USER_CODE;
	if(users)return kernel_code?MM_PHYSICAL_USER_DATA_KERNEL_CODE:MM_PHYSICAL_USER_DATA;
	if(kernel_code)return MM_PHYSICAL_KERNEL_CODE;
	return MM_PHYSICAL_KERNEL;
}

// one user mapping of the page more or less, false when its count cannot tell; refcount_lock is held
static bool count_user_mapping(uintn_t physical,bool executable,bool add,bool*changed){
	page*p=mm_pfn_to_page_any(physical>>PAGE_SIZE_BITS);
	if(!p||!(p->properties&PAGE_PROP_MANAGED))return true;
	uint32_t users=p->user_mappings,code=p->user_executable_mappings;
	if(add){
		if(users==UINT32_MAX||(executable&&code==UINT32_MAX))return false;
		users++;
		if(executable)code++;
	}else{
		if(!users||(executable&&!code))return false;
		users--;
		if(executable)code--;
	}
	mm_physical_use before=classify(p,p->user_mappings,p->user_executable_mappings,p->kernel_executable_mappings);
	if(!*changed&&before!=classify(p,users,code,p->kernel_executable_mappings)){
		mm_inventory_write_begin();
		*changed=true;
	}
	p->user_mappings=users;
	p->user_executable_mappings=code;
	return true;
}

void mm_inventory_user_mapping(uintn_t physical,size_t size,bool executable,bool add){
	bool bad=false,changed=false;
	if(!size||physical%PAGE_SIZE||size%PAGE_SIZE)return;
	uintn_t irq_flags=spinlock_lock_irqsave(&refcount_lock);
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE)
		if(!count_user_mapping(physical+offset,executable,add,&changed))bad=true;
	spinlock_unlock_irqrestore(&refcount_lock,irq_flags);
	if(changed)mm_inventory_write_end();
	WARN_ON(bad);
}

void mm_inventory_user_pages(const uintn_t*physical,size_t count,bool executable,bool add){
	bool bad=false;
	for(size_t at=0;at<count;){
		bool changed=false;
		size_t end=MIN(count,at+PAGE_COUNT_BATCH);
		uintn_t irq_flags=spinlock_lock_irqsave(&refcount_lock);
		for(;at<end;at++)if(!count_user_mapping(physical[at],executable,add,&changed))bad=true;
		spinlock_unlock_irqrestore(&refcount_lock,irq_flags);
		if(changed)mm_inventory_write_end();
	}
	WARN_ON(bad);
}

void mm_inventory_page_uses_locked(uintn_t physical,mm_physical_use*uses,size_t count){
	if(!uses||physical%PAGE_SIZE)return;
	uintn_t pfn=physical>>PAGE_SIZE_BITS;
	for(size_t at=0;at<count;){
		page*first;
		size_t span=mm_pfn_to_page_span_any(pfn,count-at,&first);
		for(size_t i=0;i<span;i++){
			page*p=first?first+i:NULL;
			uses[at+i]=classify(p,p?p->user_mappings:0,p?p->user_executable_mappings:0,p?p->kernel_executable_mappings:0);
		}
		at+=span;
		pfn+=span;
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
	bool bad=false,changed=false;
	if(!size||physical%PAGE_SIZE||size%PAGE_SIZE)return;
	uintn_t irq_flags=spinlock_lock_irqsave(&refcount_lock);
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		page*p=mm_pfn_to_page_any((physical+offset)>>PAGE_SIZE_BITS);
		if(!p||!(p->properties&PAGE_PROP_MANAGED))continue;
		uint32_t code=p->kernel_executable_mappings;
		if(add&&code!=UINT32_MAX)code++;
		else if(!add&&code)code--;
		else{
			bad=true;
			continue;
		}
		mm_physical_use before=classify(p,p->user_mappings,p->user_executable_mappings,p->kernel_executable_mappings);
		if(!changed&&before!=classify(p,p->user_mappings,p->user_executable_mappings,code)){
			mm_inventory_write_begin();
			changed=true;
		}
		p->kernel_executable_mappings=code;
	}
	spinlock_unlock_irqrestore(&refcount_lock,irq_flags);
	if(changed)mm_inventory_write_end();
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
