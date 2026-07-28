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
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<mmu.h>

typedef struct vm_struct vm_struct;
struct vm_struct{
	list node;
	uintn_t addr;
	// bytes reserved, not counting the guard page
	size_t size;
	// bytes actually backed by a page so far
	size_t populated;
};

// reservations, kept sorted by address so a free gap is easy to find
static list*vmalloc_areas=NULL;
static spinlock vmalloc_lock=spinlock_initiator;
static size_t vmalloc_bytes=0;
static size_t vmalloc_pages=0;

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
	uintn_t cur=VIRT_VMALLOC_START;
	size_t need=size+PAGE_SIZE;
	if((l=list_first(vmalloc_areas)))do{
		container_val(a,l,vm_struct,node);
		if(a->addr>=cur+need)break;
		cur=round_up(a->addr+a->size+PAGE_SIZE,PAGE_SIZE);
	}while((l=list_next(l)));
	if(unlikely(cur+need>VIRT_VMALLOC_END))return 0;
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
	/*
	 * Pages come from the buddy allocator on fault and are not zeroed, so
	 * touch the whole range. That also forces it to be populated, which is
	 * the point of asking for zeroed memory in the first place.
	 */
	if(unlikely(!(p=vmalloc(size))))return NULL;
	memset(p,0,round_up(size,PAGE_SIZE));
	return p;
}

/*
 * Populate one page. Called from the fault handler, so it must not take any
 * lock the allocator itself holds while faulting; nothing in the page or slab
 * allocator ever touches vmalloc memory, so vmalloc_lock -> page_lock is a
 * consistent order and cannot deadlock.
 */
bool mm_vmalloc_fault(fault_info*fi){
	int r;
	page*p;
	vm_struct*a;
	uintn_t va;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if(unlikely(!fi))return false;
	if(fi->addr<VIRT_VMALLOC_START||fi->addr>=VIRT_VMALLOC_END)return false;
	// only a missing translation is ours to fix
	if(fi->kind!=FAULT_TRANSLATION)return false;
	// user space must never reach the kernel vmalloc window
	if(unlikely(fi->user))return false;
	va=round_down(fi->addr,PAGE_SIZE);
	/*
	 * The lock is held across the whole operation, so a concurrent vfree()
	 * cannot release the reservation between the lookup and the mapping and
	 * leave a page mapped into a range nobody owns. Nothing in the page or
	 * slab allocator ever touches vmalloc memory, so vmalloc_lock ->
	 * page_lock is a consistent order and cannot deadlock.
	 */
	spinlock_lock(&vmalloc_lock);
	a=find_area(va);
	// a guard page, or an address nobody reserved, stays fatal
	if(!a){
		spinlock_unlock(&vmalloc_lock);
		return false;
	}
	if(unlikely(!(p=alloc_page()))){
		spinlock_unlock(&vmalloc_lock);
		log_error("out of memory populating 0x%"FMT_HN,va);
		return false;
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
	arm_inv_tlb_page_el1(va);
	a->populated+=PAGE_SIZE;
	vmalloc_pages++;
	spinlock_unlock(&vmalloc_lock);
	return true;
}

// release every page backing the range, then the range itself
static void unmap_area(vm_struct*a){
	uint8_t lvl;
	uintn_t va;
	page*p;
	table_desc*d;
	for(va=a->addr;va<a->addr+a->size;va+=PAGE_SIZE){
		if(!(d=mmu_lookup_map(va,&lvl)))continue;
		if(!d->valid||lvl!=3)continue;
		p=phys_to_page(ADDR_FROM_PAGE(d->page));
		mm_unmap_virt(va,PAGE_SIZE);
		arm_inv_tlb_page_el1(va);
		if(likely(p)){
			p->flags&=~PAGE_FLAG_VMALLOC;
			free_page(p);
			if(vmalloc_pages>0)vmalloc_pages--;
		}
	}
}

void vfree(void*addr){
	vm_struct*a;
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
	list_obj_strip(&vmalloc_areas,&a->node);
	if(vmalloc_bytes>=a->size)vmalloc_bytes-=a->size;
	spinlock_unlock(&vmalloc_lock);
	/*
	 * Unmap outside the lock: it walks page tables and frees pages, and a
	 * concurrent fault on this range can no longer find the area anyway.
	 */
	unmap_area(a);
	log_verbose("released 0x%"FMT_HN" - 0x%"FMT_HN,a->addr,a->addr+a->size);
	free(a);
}

void vmalloc_dump(void){
	char b1[32],b2[32];
	list*l;
	size_t n=0;
	struct{
		uintn_t addr;
		size_t size,populated;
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
	for(size_t i=0;i<n;i++)log_info(
		"0x%"FMT_HN" size %s populated %s",
		snap[i].addr,
		readable_float(b1,snap[i].size),
		readable_float(b2,snap[i].populated)
	);
	log_info(
		"%s reserved, %s populated",
		readable_float(b1,vmalloc_bytes),
		readable_float(b2,vmalloc_pages*PAGE_SIZE)
	);
}
