/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Virtually contiguous memory, populated on demand
 *
 * vmalloc() only reserves a range of the vmalloc window. Not a single page is
 * allocated or mapped until the memory is actually touched: the first access
 * to each page takes a translation fault, and mm_vmalloc_fault() allocates a
 * page and maps it there. A large reservation that is only partly used
 * therefore costs only the pages that were really written.
 *
 * Every reservation is followed by an unmapped guard page, so running off the
 * end of one faults on an address that belongs to no reservation and is
 * reported as a fatal fault rather than silently landing in the next one.
 *
 */

#define TAG "vmalloc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<list.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/tlb.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#ifdef CONFIG_MM_SELFTEST
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#endif
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<mmu.h>

typedef struct vm_struct vm_struct;
struct vm_struct{
	list node;
	uintn_t addr;
	// bytes reserved, not counting the guard page
	size_t size;
	// bytes actually backed by a page so far
	size_t populated;
	// mapping owns no buddy pages: it aliases a range starting at physical zero
	bool physical_zero;
	// mapping aliases externally owned pages and must only remove its PTEs
	bool external_physical;
	mem_type type;
	memory_map_flags flags;
	// exact duplicate physical-zero aliases share the reservation
	size_t refs;
};

// reservations, kept sorted by address so a free gap is easy to find
static list*vmalloc_areas=NULL;
static spinlock vmalloc_lock=spinlock_initiator;
static size_t vmalloc_bytes=0;
static size_t vmalloc_pages=0;
#ifdef CONFIG_MODULE_SELFTEST
bool vmalloc_test_fail_unmap;
#endif
#ifdef CONFIG_MM_SELFTEST
bool vmalloc_test_fault_alloc_can_block;
bool vmalloc_test_fault_alloc_fail;
#endif

size_t vmalloc_reserved(void){
	return vmalloc_bytes;
}

size_t vmalloc_populated(void){
	return vmalloc_pages*PAGE_SIZE;
}

// find the reservation covering addr, vmalloc_lock must be held
static vm_struct*find_area(uintn_t addr){
	list*l;
	if((l=list_first(vmalloc_areas)))do{
		container_val(a,l,vm_struct,node);
		if(addr<a->addr)continue;
		if(addr>=a->addr+a->size)continue;
		return a;
	}while((l=list_next(l)));
	return NULL;
}

/*
 * Find a hole big enough for size bytes plus a guard page. The list is kept
 * in address order, so the first gap that fits is the lowest one.
 */
static uintn_t find_gap(size_t size){
	list*l;
	uintn_t cur = VIRT_VMALLOC_START, end;
	size_t need;

	if (unlikely(size > VIRT_VMALLOC_SIZE - PAGE_SIZE))
		return 0;
	need = size + PAGE_SIZE;
	if((l=list_first(vmalloc_areas)))do{
		container_val(a,l,vm_struct,node);
		if (a->addr >= cur && a->addr - cur >= need)
			break;
		if (a->addr > VIRT_VMALLOC_END ||
		    a->size > VIRT_VMALLOC_END - a->addr)
			return 0;
		end = a->addr + a->size;
		if (VIRT_VMALLOC_END - end < PAGE_SIZE)
			return 0;
		cur = end + PAGE_SIZE;
	}while((l=list_next(l)));
	if (cur > VIRT_VMALLOC_END)
		return 0;
	if (unlikely(need > VIRT_VMALLOC_END - cur))
		return 0;
	return cur;
}

// keep the list sorted, vmalloc_lock must be held
static void insert_area(vm_struct*n){
	list*l;
	if((l=list_first(vmalloc_areas)))do{
		container_val(a,l,vm_struct,node);
		if(a->addr<n->addr)continue;
		list_insert(&a->node,&n->node);
		if(vmalloc_areas==&a->node)vmalloc_areas=&n->node;
		return;
	}while((l=list_next(l)));
	list_obj_add(&vmalloc_areas,&n->node);
}

void*vmalloc(size_t size){
	vm_struct*a;
	uintn_t addr;
	if(unlikely(size==0))EPRET(EINVAL);
	if (unlikely(size >= VIRT_VMALLOC_SIZE))
		EPRET(ENOMEM);
	size=round_up(size,PAGE_SIZE);
	if(unlikely(size>=VIRT_VMALLOC_SIZE))EPRET(ENOMEM);
	if(unlikely(!(a=zalloc(sizeof(vm_struct)))))EPRET(ENOMEM);
	spinlock_lock(&vmalloc_lock);
	if(unlikely((addr=find_gap(size))==0)){
		spinlock_unlock(&vmalloc_lock);
		free(a);
		EPRET(ENOMEM);
	}
	a->addr=addr;
	a->size=size;
	a->populated=0;
	insert_area(a);
	vmalloc_bytes+=size;
	spinlock_unlock(&vmalloc_lock);
	log_verbose("reserved 0x%"FMT_HN" - 0x%"FMT_HN,addr,addr+size);
	return (void*)addr;
}

void*vzalloc(size_t size){
	void*p;
	size_t offset, length;
	/*
	 * Pages come from the buddy allocator on fault and are not zeroed, so
	 * touch the whole range. That also forces it to be populated, which is
	 * the point of asking for zeroed memory in the first place.
	 */
	p = vmalloc(size);
	if (unlikely(!p))
		return NULL;
	length = round_up(size, PAGE_SIZE);
	for (offset = 0; offset < length; offset += PAGE_SIZE) {
		fault_info fi = {
			.addr = (uintn_t)p + offset,
			.kind = FAULT_TRANSLATION,
		};
		if (unlikely(!mm_vmalloc_fault(&fi))) {
			vfree(p);
			EPRET(ENOMEM);
		}
	}
	memset(p, 0, length);
	return p;
}

uintn_t vmalloc_reserve_boot(size_t size){
	vm_struct*a;
	if(unlikely(!size||size%PAGE_SIZE||size>=VIRT_VMALLOC_SIZE||!(a=zalloc(sizeof(*a)))))return 0;
	spinlock_lock(&vmalloc_lock);
	if(likely((a->addr=find_gap(size)))){
		a->size=a->populated=size,a->external_physical=true;
		a->type=MEM_KERNEL,a->flags.num=MEM_FLAG_RW,a->refs=1;
		insert_area(a);
		vmalloc_bytes+=size;
	}
	spinlock_unlock(&vmalloc_lock);
	if(unlikely(!a->addr)){
		free(a);
		return 0;
	}
	return a->addr;
}

void*vmap_phys(uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	vm_struct*a;
	uintn_t addr;
	int r;
	if(unlikely(!len||phys%PAGE_SIZE||len%PAGE_SIZE))EPRET(EINVAL);
	if(unlikely(phys>PHY_ADDR_MAX||len-1>PHY_ADDR_MAX-phys))EPRET(ERANGE);
	if(unlikely(len>=VIRT_VMALLOC_SIZE))EPRET(ENOMEM);
	memory_map request={
		.base=phys,.size=len,.type=type,.flags=flags
	};
	int conflict=mm_phy_mapping_conflict_check(&request);
	if(conflict)EPRET(conflict);
	if(unlikely(!(a=zalloc(sizeof(*a)))))EPRET(ENOMEM);
	spinlock_lock(&vmalloc_lock);
	if(unlikely((addr=find_gap(len))==0)){
		spinlock_unlock(&vmalloc_lock);
		free(a);
		EPRET(ENOMEM);
	}
	if(unlikely((r=mm_map_virt_to_phy(addr,phys,len,type,flags))!=0)){
		/* A mapper may have installed a prefix before running out of tables. */
		(void)mm_unmap_virt(addr,len);
		spinlock_unlock(&vmalloc_lock);
		free(a);
		EPRET(r);
	}
	a->addr=addr,a->size=len,a->populated=len,a->external_physical=true;
	a->type=type,a->flags=flags,a->refs=1;
	insert_area(a);
	vmalloc_bytes+=len;
	spinlock_unlock(&vmalloc_lock);
	return (void*)addr;
}

void*vmap_pages(page*const*pages,size_t n,memory_map_flags flags){
	vm_struct*a;
	uintn_t addr;
	size_t len,i,run;
	int r=0;
	if(unlikely(!pages||!n))EPRET(EINVAL);
	if(unlikely(n>=VIRT_VMALLOC_SIZE/PAGE_SIZE))EPRET(ENOMEM);
	len=n*PAGE_SIZE;
	if(unlikely(!(a=zalloc(sizeof(*a)))))EPRET(ENOMEM);
	spinlock_lock(&vmalloc_lock);
	if(unlikely((addr=find_gap(len))==0)){
		spinlock_unlock(&vmalloc_lock);
		free(a);
		EPRET(ENOMEM);
	}
	// pages that follow one another in memory go in one call
	for(i=0;i<n&&!r;i+=run){
		uintn_t phys=page_to_phys(pages[i]);
		for(run=1;i+run<n&&page_to_phys(pages[i+run])==phys+run*PAGE_SIZE;run++);
		r=mm_map_virt_to_phy(addr+i*PAGE_SIZE,phys,run*PAGE_SIZE,MEM_KERNEL,flags);
	}
	if(unlikely(r!=0)){
		(void)mm_unmap_virt(addr,len);
		spinlock_unlock(&vmalloc_lock);
		free(a);
		EPRET(r);
	}
	a->addr=addr,a->size=len,a->populated=len,a->external_physical=true;
	a->type=MEM_KERNEL,a->flags=flags,a->refs=1;
	insert_area(a);
	vmalloc_bytes+=len;
	spinlock_unlock(&vmalloc_lock);
	return (void*)addr;
}

void*vmap_phys_zero(size_t len,mem_type type,memory_map_flags flags){
	vm_struct*a;
	list*l;
	uintn_t addr;
	int r;
	if(unlikely(!len||len%PAGE_SIZE))EPRET(EINVAL);
	if(unlikely((uint64_t)len>(uint64_t)PHY_ADDR_MAX+1))EPRET(ERANGE);
	if(unlikely(len>=VIRT_VMALLOC_SIZE))EPRET(ENOMEM);
	if(unlikely(!(a=zalloc(sizeof(*a)))))EPRET(ENOMEM);
	spinlock_lock(&vmalloc_lock);
	if((l=list_first(vmalloc_areas)))do{
		container_val(found,l,vm_struct,node);
		if(!found->physical_zero)continue;
		if(found->size==len){
			if(found->type!=type||found->flags.num!=flags.num){
				r=EADDRINUSE;
				goto fail_locked;
			}
			if(unlikely(found->refs==SIZE_MAX)){
				r=EOVERFLOW;
				goto fail_locked;
			}
			found->refs++;
			addr=found->addr;
			spinlock_unlock(&vmalloc_lock);
			free(a);
			return (void*)addr;
		}
		if(found->type!=type||found->flags.num!=flags.num){
			r=EADDRINUSE;
			goto fail_locked;
		}
	}while((l=list_next(l)));
	if(unlikely((addr=find_gap(len))==0)){
		r=ENOMEM;
		goto fail_locked;
	}
	if(unlikely((r=mm_map_virt_to_phy(addr,0,len,type,flags))!=0)){
		/* A mapper may have installed a prefix before running out of tables. */
		(void)mm_unmap_virt(addr,len);
		goto fail_locked;
	}
	a->addr=addr,a->size=len,a->populated=len;
	a->physical_zero=true,a->external_physical=true;
	a->type=type,a->flags=flags,a->refs=1;
	insert_area(a);
	vmalloc_bytes+=len;
	spinlock_unlock(&vmalloc_lock);
	return (void*)addr;
	fail_locked:
	spinlock_unlock(&vmalloc_lock);
	free(a);
	EPRET(r);
}

/* Allocate outside vmalloc_lock, then revalidate before publishing the page. */
bool mm_vmalloc_fault(fault_info*fi){
	int r;
	page*p;
	vm_struct*a;
	uintn_t va;
	u8 level;
	table_desc *d;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if(unlikely(!fi))return false;
	if(fi->addr<VIRT_VMALLOC_START||fi->addr>=VIRT_VMALLOC_END)return false;
	// only a missing translation is ours to fix
	if(fi->kind!=FAULT_TRANSLATION)return false;
	// user space must never reach the kernel vmalloc window
	if(unlikely(fi->user))return false;
	va=round_down(fi->addr,PAGE_SIZE);
	spinlock_lock(&vmalloc_lock);
	a=find_area(va);
	// a guard page, or an address nobody reserved, stays fatal
	if(!a||a->external_physical){
		spinlock_unlock(&vmalloc_lock);
		return false;
	}
	spinlock_unlock(&vmalloc_lock);
#ifdef CONFIG_MM_SELFTEST
	vmalloc_test_fault_alloc_can_block = sched_can_block();
	if (unlikely(__atomic_exchange_n(&vmalloc_test_fault_alloc_fail,
		false, __ATOMIC_ACQ_REL)))
		return false;
#endif
	if(unlikely(!(p=alloc_page()))){
		log_error("out of memory populating 0x%"FMT_HN,va);
		return false;
	}
	spinlock_lock(&vmalloc_lock);
	a = find_area(va);
	if (!a || a->external_physical) {
		spinlock_unlock(&vmalloc_lock);
		free_page(p);
		return false;
	}
	d = mmu_lookup_map(va, &level);
	if (d && d->valid) {
		spinlock_unlock(&vmalloc_lock);
		free_page(p);
		return true;
	}
	p->flags|=PAGE_FLAG_VMALLOC;
	/*
	 * Go through mm_map_virt_to_phy rather than mmu_virtual_table: that
	 * global still holds the *physical* address the root table had before
	 * the jump to the virtual kernel, while this picks the live table out
	 * of TTBR1 and converts it properly.
	 */
	r=mm_map_virt_to_phy(va,page_to_phys(p),PAGE_SIZE,MEM_KERNEL,flags);
	if(unlikely(r!=0)){
		spinlock_unlock(&vmalloc_lock);
		log_error("map 0x%"FMT_HN" failed: %s",va,strerror(r));
		free_page(p);
		return false;
	}
	arch_flush_tlb_after_map(va);
	a->populated+=PAGE_SIZE;
	vmalloc_pages++;
#ifdef CONFIG_MM_SELFTEST
	task*owner=task_current();
	if(owner)owner->vmalloc_test_populated++;
#endif
	spinlock_unlock(&vmalloc_lock);
	return true;
}

// release every page backing the range, then the range itself
static int unmap_area(vm_struct*a){
	int r,status=0;
	uint8_t lvl;
	uintn_t va;
	page*p;
	table_desc*d;
#ifdef CONFIG_MODULE_SELFTEST
	if(vmalloc_test_fail_unmap){
		vmalloc_test_fail_unmap=false;
		return ENOMEM;
	}
#endif
	if(a->external_physical)return mm_unmap_virt(a->addr,a->size);
	for(va=a->addr;va<a->addr+a->size;va+=PAGE_SIZE){
		if(!(d=mmu_lookup_map(va,&lvl)))continue;
		if(!d->valid||lvl!=MMU_LAST_LEVEL)continue;
		p=phys_to_page(ADDR_FROM_PAGE(d->page));
		if(unlikely((r=mm_unmap_virt(va,PAGE_SIZE))!=0)){
			if(!status)status=r;
			continue;
		}
		arch_flush_tlb_page(va);
		if(likely(p)){
			p->flags&=~PAGE_FLAG_VMALLOC;
			free_page(p);
#ifdef CONFIG_MM_SELFTEST
			task*owner=task_current();
			if(owner)owner->vmalloc_test_released++;
#endif
			if(vmalloc_pages>0)vmalloc_pages--;
		}
	}
	return status;
}

#ifdef CONFIG_MODULES
static int vfree_internal(void*addr){
	vm_struct*a;
	int r;
	uintn_t va=(uintn_t)addr;
	if(unlikely(!addr))return 0;
	if(WARN_ON(va<VIRT_VMALLOC_START||va>=VIRT_VMALLOC_END))return EINVAL;
	spinlock_lock(&vmalloc_lock);
	if(unlikely(!(a=find_area(va)))){
		spinlock_unlock(&vmalloc_lock);
		WARN_ON(true);
		return ENOENT;
	}
	if(unlikely(a->addr!=va)){
		// only the pointer vmalloc() returned may be freed
		spinlock_unlock(&vmalloc_lock);
		WARN_ON(true);
		return EINVAL;
	}
	if(a->physical_zero&&a->refs>1){
		a->refs--;
		spinlock_unlock(&vmalloc_lock);
		return 0;
	}
	/* Keep the reservation visible until all of its old PTEs are gone. */
	if(unlikely((r=unmap_area(a))!=0)){
		spinlock_unlock(&vmalloc_lock);
		return r;
	}
	list_obj_strip(&vmalloc_areas,&a->node);
	if(vmalloc_bytes>=a->size)vmalloc_bytes-=a->size;
	spinlock_unlock(&vmalloc_lock);
	log_verbose("released 0x%"FMT_HN" - 0x%"FMT_HN,a->addr,a->addr+a->size);
	free(a);
	return 0;
}

void vfree(void*addr){
	int r=vfree_internal(addr);
	if(r)log_error("release 0x%"FMT_HN" failed: %s",(uintn_t)addr,strerror(r));
}

int vfree_checked(void*addr){return vfree_internal(addr);}
#else
void vfree(void*addr){
	vm_struct*a;
	int r;
	uintn_t va=(uintn_t)addr;
	if(unlikely(!addr))return;
	if(WARN_ON(va<VIRT_VMALLOC_START||va>=VIRT_VMALLOC_END))return;
	spinlock_lock(&vmalloc_lock);
	if(unlikely(!(a=find_area(va)))){
		spinlock_unlock(&vmalloc_lock);
		WARN_ON(true);
		return;
	}
	if(unlikely(a->addr!=va)){
		// only the pointer vmalloc() returned may be freed
		spinlock_unlock(&vmalloc_lock);
		WARN_ON(true);
		return;
	}
	if(a->physical_zero&&a->refs>1){
		a->refs--;
		spinlock_unlock(&vmalloc_lock);
		return;
	}
	/* Keep the reservation visible until all of its old PTEs are gone. */
	if(unlikely((r=unmap_area(a))!=0)){
		spinlock_unlock(&vmalloc_lock);
		log_error("release 0x%"FMT_HN" failed: %s",va,strerror(r));
		return;
	}
	list_obj_strip(&vmalloc_areas,&a->node);
	if(vmalloc_bytes>=a->size)vmalloc_bytes-=a->size;
	spinlock_unlock(&vmalloc_lock);
	log_verbose("released 0x%"FMT_HN" - 0x%"FMT_HN,a->addr,a->addr+a->size);
	free(a);
}
#endif

void vmalloc_dump(void){
	char b1[32],b2[32];
	list*l;
	size_t n=0;
	struct{
		uintn_t addr;
		size_t size;
		size_t populated;
	}snap[16];
	// snapshot first, logging allocates and would re-enter the allocator
	spinlock_lock(&vmalloc_lock);
	if((l=list_first(vmalloc_areas)))do{
		container_val(a,l,vm_struct,node);
		if(n>=ARRAYLEN(snap))break;
		snap[n].addr=a->addr;
		snap[n].size=a->size;
		snap[n].populated=a->populated;
		n++;
	}while((l=list_next(l)));
	spinlock_unlock(&vmalloc_lock);
for(size_t i=0;i<n;i++)log_debug(
		"0x%"FMT_HN" size %s populated %s",
		snap[i].addr,
		readable_float(b1,snap[i].size),
		readable_float(b2,snap[i].populated)
	);
log_debug(
		"%s reserved, %s populated",
		readable_float(b1,vmalloc_bytes),
		readable_float(b2,vmalloc_pages*PAGE_SIZE)
	);
}
