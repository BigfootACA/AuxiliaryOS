/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * User address spaces and their regions
 *
 */

#define TAG "vma"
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
#include<kernel/memory.h>
#include<platform.h>
#include<context.h>
#include<mmu.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<kernel/filesystem.h>
#include<kernel/task.h>
#include<kernel/vma.h>
#include<kernel/signal.h>
#include<kernel/swap.h>

extern void arm_inv_tlb_el1(void);

static spinlock mm_ref_lock=spinlock_initiator;
static spinlock mm_registry_lock=spinlock_initiator;
static list*mm_registry;

static mm_struct*mm_registry_get_from_locked(list*l){
	for(;l;l=list_next(l)){
		container_val(mm,l,mm_struct,registry);
		if(mm_ref(mm))return mm;
	}
	return NULL;
}

/* mm->lock is a spinlock, so growing a slab here must never reclaim or sleep. */
static vm_area*alloc_area_locked(void){
	vm_area*a=mm_slab_alloc_flags(sizeof(*a),0);
	if(a)memzero(a,sizeof(*a));
	return a;
}

// turn region protection into the flags the mapping code understands
static memory_map_flags prot_to_flags(uint32_t prot){
	memory_map_flags f={.num=0};
	if(has_bit(prot,VM_READ))f.num|=MEM_FLAG_READABLE;
	if(has_bit(prot,VM_WRITE))f.num|=MEM_FLAG_WRITABLE;
	if(has_bit(prot,VM_EXEC))f.num|=MEM_FLAG_EXECUTABLE;
	/*
	 * Write implies read at the hardware level: clearing readable clears
	 * the access flag instead of the permission bits, which turns a
	 * write-only mapping into an access flag fault nobody handles.
	 */
	if(has_bit(prot,VM_WRITE))f.num|=MEM_FLAG_READABLE;
	return f;
}

// the read only form of a region's protection, for a shared or COW mapping
static memory_map_flags prot_to_ro_flags(uint32_t prot){
	memory_map_flags f=prot_to_flags(prot);
	f.num&=~MEM_FLAG_WRITABLE;
	return f;
}

static mem_type prot_to_type(uint32_t prot){
	return has_bit(prot,VM_EXEC)?MEM_USER_CODE:MEM_USER;
}

mm_struct*mm_new(void){
	mm_struct*mm;
	if(unlikely(!(mm=zalloc(sizeof(mm_struct)))))EPRET(ENOMEM);
	mm->lock=(spinlock)spinlock_initiator;
	mm->refcnt=1;
	if(unlikely(!(mm->root=mmu_alloc_tbl()))){
		free(mm);
		EPRET(ENOMEM);
	}
	mm->stack_top=VIRT_USER_STACK_TOP;
	spinlock_lock(&mm_registry_lock);
	list_obj_insert(&mm_registry,&mm->registry);
	spinlock_unlock(&mm_registry_lock);
	return mm;
}

mm_struct*mm_ref(mm_struct*mm){
	if(likely(mm)){
		spinlock_lock(&mm_ref_lock);
		if(likely(mm->refcnt>0))mm->refcnt++;
		else mm=NULL;
		spinlock_unlock(&mm_ref_lock);
	}
	return mm;
}

// release every page a region has mapped, mm->lock must be held
static void unmap_area_pages(mm_struct*mm,vm_area*a){
	uintn_t va;
	uint8_t lvl;
	table_desc*d;
	page*p;
	for(va=a->start;va<a->end;va+=PAGE_SIZE){
		if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid||lvl!=3){
			if(mm_swap_discard(mm,va)&&mm->swapped_pages>0)
				mm->swapped_pages--;
			continue;
		}
		p=has_bit(a->flags,VM_PFNMAP)?NULL:
			phys_to_page(ADDR_FROM_PAGE(d->page));
		if(mmu_unmap_virt(mm->root,va,PAGE_SIZE)!=0)continue;
		/*
		 * A copy-on-write page is shared with another address space,
		 * so dropping our mapping only drops one reference. The page
		 * itself goes when the last sharer lets go of it.
		 */
		if(likely(p)){
			page_owner_clear(p,mm,va);
			if(page_ref_dec(p)==0)free_page(p);
		}
		if(mm->mapped_pages>0)mm->mapped_pages--;
	}
}

static void free_area(mm_struct*mm,vm_area*a){
	unmap_area_pages(mm,a);
	if(a->backing)file_unref(a->backing);
	free(a);
}

void mm_unref(mm_struct*mm){
	list*l,*n;
	if(unlikely(!mm))return;
	spinlock_lock(&mm_ref_lock);
	if(unlikely(mm->refcnt<=0)){
		spinlock_unlock(&mm_ref_lock);
		return;
	}
	mm->refcnt--;
	if(mm->refcnt>0){
		spinlock_unlock(&mm_ref_lock);
		return;
	}
	spinlock_unlock(&mm_ref_lock);
	spinlock_lock(&mm_registry_lock);
	list_obj_strip(&mm_registry,&mm->registry);
	spinlock_unlock(&mm_registry_lock);
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		n=list_next(l);
		container_val(a,l,vm_area,node);
		list_obj_strip(&mm->areas,&a->node);
		free_area(mm,a);
	}while((l=n));
	spinlock_unlock(&mm->lock);
	/*
	 * Every leaf mapping is gone, so this only reclaims the tables
	 * themselves. The hardware root level is architecture-defined.
	 */
	if(mm->root)mmu_free_tbl_rec(mm->root,MMU_ROOT_LEVEL);
	mm_swap_drop_mm(mm);
	// a full flush, the address space this ASID described is gone
	arm_inv_tlb_el1();
	free(mm);
}

void mm_activate(mm_struct*mm){
	if(unlikely(!mm||!mm->root))return;
	arch_mmu_activate(mm->root);
}

void mm_deactivate(void){
	arch_mmu_deactivate();
}

// the region covering addr, mm->lock must be held
static vm_area*find_area_locked(mm_struct*mm,uintn_t addr){
	list*l;
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(addr<a->start)continue;
		if(addr>=a->end)continue;
		return a;
	}while((l=list_next(l)));
	return NULL;
}

static int populate_page_locked(mm_struct*mm,vm_area*a,uintn_t addr);
static int break_cow_locked(mm_struct*mm,vm_area*a,uintn_t addr);

vm_area*mm_find_area(mm_struct*mm,uintn_t addr){
	vm_area*a;
	if(unlikely(!mm))return NULL;
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,addr);
	spinlock_unlock(&mm->lock);
	return a;
}

// keep the list sorted by start address, mm->lock must be held
static void insert_area_locked(mm_struct*mm,vm_area*n){
	list*l;
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(a->start<n->start)continue;
		list_insert(&a->node,&n->node);
		if(mm->areas==&a->node)mm->areas=&n->node;
		return;
	}while((l=list_next(l)));
	list_obj_add(&mm->areas,&n->node);
}

uintn_t mm_find_free_area(mm_struct*mm,uintn_t hint,size_t len){
	list*l;
	uintn_t cur;
	if(unlikely(!mm||len==0))return 0;
	len=round_up(len,PAGE_SIZE);
	cur=hint?round_down(hint,PAGE_SIZE):VIRT_USER_MMAP_BASE;
	if(cur<VIRT_USER_START)cur=VIRT_USER_START;
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		// regions are sorted, so the first gap that fits is the lowest
		if(a->end<=cur)continue;
		if(a->start>=cur+len)break;
		cur=a->end;
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	// leave the stack region alone
	if(cur+len>VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE)return 0;
	return cur;
}

int mm_map_area(
	mm_struct*mm,
	uintn_t start,
	size_t len,
	uint32_t prot,
	uint32_t flags,
	file*backing,
	off_t offset
){
	vm_area*a;
	uintn_t end;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(start<VIRT_USER_START))RET(EINVAL);
	if(unlikely(end>VIRT_USER_END||end<=start))RET(EINVAL);
	// replace anything already covering this range
	mm_unmap_area(mm,start,end-start);
	if(unlikely(!(a=zalloc(sizeof(vm_area)))))RET(ENOMEM);
	a->start=start;
	a->end=end;
	a->prot=prot;
	a->flags=flags;
	a->offset=offset;
	a->backing=backing?file_ref(backing):NULL;
	spinlock_lock(&mm->lock);
	insert_area_locked(mm,a);
	spinlock_unlock(&mm->lock);
	return 0;
}

int mm_unmap_area(mm_struct*mm,uintn_t start,size_t len){
	list*l,*n;
	vm_area*tail;
	uintn_t end;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		n=list_next(l);
		container_val(a,l,vm_area,node);
		// no overlap at all
		if(a->end<=start)continue;
		if(a->start>=end)continue;
		if(a->start>=start&&a->end<=end){
			// entirely inside the range, drop it
			list_obj_strip(&mm->areas,&a->node);
			free_area(mm,a);
			continue;
		}
		if(a->start<start&&a->end>end){
			/*
			 * The range punches a hole in the middle, so the tail
			 * becomes a region of its own and the original keeps
			 * the head.
			 */
			if(unlikely(!(tail=alloc_area_locked()))){
				/*
				 * Reporting success here would tell the caller
				 * its memory was released when the region is
				 * still completely intact.
				 */
				spinlock_unlock(&mm->lock);
				RET(ENOMEM);
			}
			tail->start=end;
			tail->end=a->end;
			tail->prot=a->prot;
			tail->flags=a->flags;
			tail->backing=a->backing?file_ref(a->backing):NULL;
			tail->offset=a->offset+(off_t)(end-a->start);
			// release only the pages the hole covers
			{
				vm_area hole=*a;
				hole.start=start,hole.end=end;
				hole.backing=NULL;
				unmap_area_pages(mm,&hole);
			}
			a->end=start;
			insert_area_locked(mm,tail);
			continue;
		}
		// overlaps one end, trim it back
		{
			vm_area cut=*a;
			cut.backing=NULL;
			if(a->start<start)cut.start=start,cut.end=a->end;
			else cut.start=a->start,cut.end=end;
			unmap_area_pages(mm,&cut);
		}
		if(a->start<start)a->end=start;
		else{
			a->offset+=(off_t)(end-a->start);
			a->start=end;
		}
	}while((l=n));
	spinlock_unlock(&mm->lock);
	return 0;
}

/*
 * Install a page supplied directly by a file mapping. The file keeps its
 * original reference; the user mapping takes one more and unmap_area_pages()
 * drops it. This is used only for MAP_SHARED, so private mappings retain the
 * ordinary copy/COW behavior.
 */
static int populate_shared_file_page_locked(
	mm_struct*mm,vm_area*a,uintn_t va
){
	file_flag access;
	uintptr_t source=0;
	uintn_t phys;
	size_t backing_size,length;
	off_t offset;
	page*p;
	int r;
	if(unlikely(!mm||!a||!a->backing||!has_bit(a->flags,VM_SHARED)))
		RET(ENOTSUP);
	offset=a->offset+(off_t)(va-a->start);
	length=MIN(PAGE_SIZE,(size_t)(a->end-va));
	if(file_get_size(a->backing,&backing_size)==0){
		if(unlikely(offset<0||(size_t)offset>=backing_size))RET(EFAULT);
		length=MIN(length,backing_size-(size_t)offset);
	}
	access=has_bit(a->prot,VM_WRITE)?FILE_WRITE:FILE_READ;
	if((r=file_map(a->backing,&source,offset,length,access))!=0)return r;
	if(unlikely(!source||(source%PAGE_SIZE)!=0))RET(ENOTSUP);
	phys=mm_virt_to_phys((uintn_t)source);
	if(unlikely(phys==UINTN_MAX||(phys%PAGE_SIZE)!=0))RET(ENOTSUP);
	p=phys_to_page(phys);
	if(p&&page_ref_inc(p)>1){
		if(unlikely(has_bit(a->flags,VM_PFNMAP))){
			page_ref_dec(p);
			RET(EFAULT);
		}
	}else{
		p=NULL;
		a->flags|=VM_PFNMAP;
	}
	r=mmu_map_virt_to_phy(
		mm->root,va,phys,PAGE_SIZE,
		prot_to_type(a->prot),prot_to_flags(a->prot)
	);
	if(unlikely(r!=0)){
		if(p)page_ref_dec(p);
		return r;
	}
	arm_inv_tlb_page_el1(va);
	/* A direct file page remains shared with its kernel/file owner. */
	page_owner_set(p,NULL,0);
	mm->mapped_pages++;
	return 0;
}

size_t mm_invalidate_file_mappings(
	mm_file_mapping_match_fn match,const void*data
){
	mm_struct*mm=NULL,*next=NULL;
	list*l;
	size_t invalidated=0;
	if(unlikely(!match))return 0;
	spinlock_lock(&mm_registry_lock);
	mm=mm_registry_get_from_locked(list_first(mm_registry));
	spinlock_unlock(&mm_registry_lock);
	while(mm){
		bool changed=false;
		spinlock_lock(&mm_registry_lock);
		next=mm_registry_get_from_locked(list_next(&mm->registry));
		spinlock_unlock(&mm_registry_lock);
		spinlock_lock(&mm->lock);
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
			if(!a->backing||!has_bit(a->flags,VM_SHARED)||
			   !match(a->backing,data))continue;
			unmap_area_pages(mm,a);
			a->flags&=~VM_PFNMAP;
			invalidated++,changed=true;
		}while((l=list_next(l)));
		spinlock_unlock(&mm->lock);
		if(changed)arm_inv_tlb_el1();
		mm_unref(mm);
		mm=next;
	}
	return invalidated;
}

/*
 * Back one page of a region with real memory. Anonymous pages start as
 * zeroes; a private file backed page is filled from the file, and the tail
 * past the end of the file is zeroed.
 */
static int populate_page_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	page*p;
	uintn_t va;
	size_t off,got=0;
	void*dst;
	bool swapped;
	if(unlikely(!mm||!a))RET(EINVAL);
	va=round_down(addr,PAGE_SIZE);
	if(unlikely(va<a->start||va>=a->end))RET(EINVAL);
	swapped=mm_swap_contains(mm,va);
	if(!swapped&&a->backing&&has_bit(a->flags,VM_SHARED)&&
	   populate_shared_file_page_locked(mm,a,va)==0)return 0;
	if(unlikely(!(p=alloc_pages_flags(0,0))))return ENOMEM;
	dst=page_to_virt(p);
	if(swapped){
		if(unlikely((r=mm_swap_read(mm,va,dst))!=0)){
			free_page(p);
			RET(r);
		}
	}else memzero(dst,PAGE_SIZE);
	if(!swapped&&a->backing){
		off=(size_t)a->offset+(va-a->start);
		/*
		 * file_pread reports a short read as EIO, and the last page of
		 * a file legitimately is short, so fall back to a plain read
		 * for that case. Both leave the handle's position alone: the
		 * region shares its backing handle with whatever descriptor
		 * the process mapped it through, and dragging that position
		 * around on every fault would be visible to the program.
		 */
		if(file_pread(a->backing,(off_t)off,dst,PAGE_SIZE)!=0){
			off_t saved=0;
			if(file_get_pos(a->backing,&saved)!=0)saved=0;
			if(file_set_pos(a->backing,(off_t)off)==0)
				file_read(a->backing,dst,PAGE_SIZE,&got);
			file_set_pos(a->backing,saved);
		}
	}
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(p),PAGE_SIZE,
		prot_to_type(a->prot),prot_to_flags(a->prot)
	);
	if(unlikely(r!=0)){
		free_page(p);
		RET(r);
	}
	arm_inv_tlb_page_el1(va);
	page_owner_set(p,mm,va);
	mm->mapped_pages++;
	if(swapped&&mm_swap_discard(mm,va)&&mm->swapped_pages>0)
		mm->swapped_pages--;
	return 0;
}

int mm_populate_page(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	vm_area*current;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm||!a))RET(EINVAL);
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||current!=a))r=EINVAL;
	else r=populate_page_locked(mm,current,va);
	spinlock_unlock(&mm->lock);
	return r;
}

/*
 * The kernel address of a user page, mapping it first when it is missing.
 *
 * `write` must be set by every caller that intends to modify the page. The
 * linear map alias this returns is writable no matter what the *user*
 * descriptor says, so writing through it without breaking copy-on-write
 * first would silently modify a page another address space still shares.
 */
static void*user_page_kaddr_locked(
	mm_struct*mm,vm_area*a,uintn_t addr,bool write
){
	uint8_t lvl;
	table_desc*d;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if((d=mmu_lookup_map_in(mm->root,va,&lvl))&&d->valid&&lvl==3){
		// a shared page has to become private before it can be written
		if(write&&a&&has_bit(a->flags,VM_COW)){
			if(break_cow_locked(mm,a,va)!=0)return NULL;
			if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid)
				return NULL;
		}
		return (void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
	}
	if(!a)return NULL;
	if(populate_page_locked(mm,a,va)!=0)return NULL;
	if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid)return NULL;
	return (void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
}

int mm_write_user(mm_struct*mm,uintn_t addr,const void*src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	if(unlikely(!mm||!src))RET(EINVAL);
	while(done<len){
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,addr+done);
		k=a?user_page_kaddr_locked(mm,a,addr+done,true):NULL;
		if(unlikely(!k)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		chunk=MIN(len-done,PAGE_SIZE-((addr+done)%PAGE_SIZE));
		memcpy(k+((addr+done)%PAGE_SIZE),src+done,chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

int mm_zero_user(mm_struct*mm,uintn_t addr,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	if(unlikely(!mm))RET(EINVAL);
	while(done<len){
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,addr+done);
		k=a?user_page_kaddr_locked(mm,a,addr+done,true):NULL;
		if(unlikely(!k)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		chunk=MIN(len-done,PAGE_SIZE-((addr+done)%PAGE_SIZE));
		memzero(k+((addr+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

/*
 * Copy across the user boundary.
 *
 * Both directions go through the kernel's linear mapping of the underlying
 * page rather than dereferencing the user pointer directly. That keeps them
 * correct whether or not PSTATE.PAN is set, and it means a bad user pointer
 * comes back as EFAULT instead of as a fault inside the kernel.
 */
int mm_copy_from_user(mm_struct*mm,void*dst,uintn_t src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	if(unlikely(!mm||!dst))RET(EINVAL);
	if(unlikely(src<VIRT_USER_START||src+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(src+len<src))RET(EFAULT);
	while(done<len){
		// the source has to be inside a readable region
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,src+done);
		if(unlikely(!a||!has_bit(a->prot,VM_READ)))k=NULL;
		else k=user_page_kaddr_locked(mm,a,src+done,false);
		if(unlikely(!k)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		chunk=MIN(len-done,PAGE_SIZE-((src+done)%PAGE_SIZE));
		memcpy(dst+done,k+((src+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

int mm_copy_to_user(mm_struct*mm,uintn_t dst,const void*src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	if(unlikely(!mm||!src))RET(EINVAL);
	if(unlikely(dst<VIRT_USER_START||dst+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(dst+len<dst))RET(EFAULT);
	while(done<len){
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,dst+done);
		if(unlikely(!a||!has_bit(a->prot,VM_WRITE)))k=NULL;
		else k=user_page_kaddr_locked(mm,a,dst+done,true);
		if(unlikely(!k)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		chunk=MIN(len-done,PAGE_SIZE-((dst+done)%PAGE_SIZE));
		memcpy(k+((dst+done)%PAGE_SIZE),src+done,chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

/*
 * Copy a NUL terminated string out of user space, one byte at a time so that
 * a string running up to the end of a region is not treated as a fault.
 */
int mm_copy_str_from_user(mm_struct*mm,char*dst,uintn_t src,size_t len){
	size_t i;
	if(unlikely(!mm||!dst||len==0))RET(EINVAL);
	for(i=0;i<len;i++){
		if(unlikely(mm_copy_from_user(mm,dst+i,src+i,1)!=0))RET(EFAULT);
		if(!dst[i])return 0;
	}
	dst[len-1]=0;
	RET(ENAMETOOLONG);
}

bool mm_user_fault(fault_info*fi){
	task*t;
	mm_struct*mm;
	vm_area*a;
	int r=EFAULT;
	bool handled=false;
	if(unlikely(!fi||!fi->user))return false;
	if(unlikely(!(t=task_current())||!(mm=t->mm)))return false;
	if(unlikely(fi->addr>=VIRT_USER_END))return false;
	spinlock_lock(&mm->lock);
	if(!(a=find_area_locked(mm,fi->addr)))goto out;
	// a write to a region that is not writable is a real access violation
	if(fi->write&&!has_bit(a->prot,VM_WRITE))goto out;
	if(fi->exec&&!has_bit(a->prot,VM_EXEC))goto out;
	switch(fi->kind){
		case FAULT_TRANSLATION:
			// the page has never been touched, back it now
			r=populate_page_locked(mm,a,fi->addr);
			handled=r==0||r==ENOMEM;
			break;
		case FAULT_PERMISSION:
			/*
			 * The region allows the access but the descriptor does
			 * not, which is exactly what a copy-on-write page looks
			 * like on its first write.
			 */
			if(!fi->write||!has_bit(a->flags,VM_COW))break;
			r=break_cow_locked(mm,a,fi->addr);
			handled=r==0||r==ENOMEM;
			break;
		default:break;
	}
	out:
	spinlock_unlock(&mm->lock);
	if(unlikely(r==ENOMEM))
		/* OOM is not an address error: terminate without SIGSEGV. */
		signal_raise(SIGKILL,SI_KERNEL,fi->addr);
	return handled;
}

size_t mm_mapped_pages(mm_struct*mm){
	return mm?mm->mapped_pages:0;
}

/*
 * Give one copy-on-write page a private copy.
 *
 * The page is currently mapped read only and shared with at least one other
 * address space. When we are the last user there is nobody to be private
 * from, so the mapping is simply made writable again instead of copying.
 */
static int break_cow_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	uint8_t lvl;
	table_desc*d;
	page*old,*new;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm||!a))RET(EINVAL);
	if(unlikely(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid||lvl!=3))
		RET(EFAULT);
	if(unlikely(!(old=phys_to_page(ADDR_FROM_PAGE(d->page)))))RET(EFAULT);
	if(page_ref_read(old)<=1){
		// sole owner, just restore write access
		r=mmu_map_virt_to_phy(
			mm->root,va,page_to_phys(old),PAGE_SIZE,
			prot_to_type(a->prot),prot_to_flags(a->prot)
		);
		if(unlikely(r!=0))RET(r);
		arm_inv_tlb_page_el1(va);
		page_owner_set(old,mm,va);
		return 0;
	}
	if(unlikely(!(new=alloc_pages_flags(0,0))))return ENOMEM;
	memcpy(page_to_virt(new),page_to_virt(old),PAGE_SIZE);
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(new),PAGE_SIZE,
		prot_to_type(a->prot),prot_to_flags(a->prot)
	);
	if(unlikely(r!=0)){
		free_page(new);
		RET(r);
	}
	arm_inv_tlb_page_el1(va);
	page_owner_set(new,mm,va);
	page_owner_set(old,NULL,0);
	// one fewer sharer of the original
	if(page_ref_dec(old)==0)free_page(old);
	return 0;
}

int mm_break_cow(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	vm_area*current;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm||!a))RET(EINVAL);
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||current!=a))r=EINVAL;
	else r=break_cow_locked(mm,current,va);
	spinlock_unlock(&mm->lock);
	return r;
}

// map a page read only into both address spaces and count the extra sharer
static int share_cow_page(mm_struct*dst,vm_area*a,uintn_t va,page*p){
	int r;
	/* Hold the frame before publishing a second hardware-visible mapping. */
	if(unlikely(page_ref_inc(p)<=1))RET(EFAULT);
	r=mmu_map_virt_to_phy(
		dst->root,va,page_to_phys(p),PAGE_SIZE,
		prot_to_type(a->prot),prot_to_ro_flags(a->prot)
	);
	if(unlikely(r!=0)){
		page_ref_dec(p);
		RET(r);
	}
	page_owner_set(p,NULL,0);
	dst->mapped_pages++;
	return 0;
}

mm_struct*mm_clone(mm_struct*src){
	int r;
	list*l;
	uint8_t lvl;
	uintn_t va;
	table_desc*d;
	page*p;
	vm_area*n;
	mm_struct*dst;
	bool failed=false,pfnmap;
	if(unlikely(!src))EPRET(EINVAL);
	if(unlikely(!(dst=mm_new())))return NULL;
	dst->brk_start=src->brk_start;
	dst->brk_end=src->brk_end;
	dst->stack_top=src->stack_top;
	spinlock_lock(&src->lock);
	if((l=list_first(src->areas)))do{
		container_val(a,l,vm_area,node);
		if(unlikely(!(n=alloc_area_locked()))){
			failed=true;
			break;
		}
		n->start=a->start;
		n->end=a->end;
		n->prot=a->prot;
		pfnmap=has_bit(a->flags,VM_PFNMAP);
		/* The child faults against whatever storage the file exposes now. */
		n->flags=a->flags&~VM_PFNMAP;
		n->offset=a->offset;
		n->backing=a->backing?file_ref(a->backing):NULL;
		/*
		 * A private region becomes copy-on-write in both address
		 * spaces. A shared one is left alone: both sides are supposed
		 * to see each other's writes.
		 */
		if(!has_bit(a->flags,VM_SHARED)){
			n->flags|=VM_COW;
			a->flags|=VM_COW;
		}
		insert_area_locked(dst,n);
		/* Device/PFN mappings are re-established lazily through file_map(). */
		if(pfnmap)continue;
		// carry over every page that is already backed
		for(va=a->start;va<a->end;va+=PAGE_SIZE){
			if(!(d=mmu_lookup_map_in(src->root,va,&lvl))||!d->valid||lvl!=3){
				r=mm_swap_clone_page(src,dst,va);
				if(r==1)dst->swapped_pages++;
				else if(r!=0){failed=true;break;}
				continue;
			}
			if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
			if(has_bit(n->flags,VM_COW)){
				if(share_cow_page(dst,n,va,p)!=0){failed=true;break;}
				/*
				 * The parent has to lose write access too,
				 * otherwise it could modify a page the child
				 * is still sharing.
				 */
				r=mmu_map_virt_to_phy(
					src->root,va,page_to_phys(p),PAGE_SIZE,
					prot_to_type(a->prot),prot_to_ro_flags(a->prot)
				);
				if(unlikely(r!=0)){
					failed=true;
					break;
				}
				arm_inv_tlb_page_el1(va);
			}else{
				if(unlikely(page_ref_inc(p)<=1)){
					failed=true;
					break;
				}
				r=mmu_map_virt_to_phy(
					dst->root,va,page_to_phys(p),PAGE_SIZE,
					prot_to_type(a->prot),prot_to_flags(a->prot)
				);
				if(r!=0){
					page_ref_dec(p);
					failed=true;
					break;
				}
				page_owner_set(p,NULL,0);
				dst->mapped_pages++;
			}
		}
		if(failed)break;
	}while((l=list_next(l)));
	spinlock_unlock(&src->lock);
	if(failed){
		mm_unref(dst);
		EPRET(ENOMEM);
	}
	return dst;
}

/*
 * Cut a region in two at addr, mm->lock must be held. The original keeps the
 * head and a new region takes the tail; between them they describe exactly
 * what the one region described before, so no mapping changes.
 */
static int split_area_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	vm_area*tail;
	if(addr<=a->start||addr>=a->end)return 0;
	if(unlikely(!(tail=alloc_area_locked())))return ENOMEM;
	tail->start=addr;
	tail->end=a->end;
	tail->prot=a->prot;
	tail->flags=a->flags;
	tail->backing=a->backing?file_ref(a->backing):NULL;
	tail->offset=a->offset+(off_t)(addr-a->start);
	a->end=addr;
	insert_area_locked(mm,tail);
	return 0;
}

int mm_protect_area(mm_struct*mm,uintn_t start,size_t len,uint32_t prot){
	list*l,*n;
	uintn_t va,end,phys;
	uint8_t lvl;
	table_desc*d;
	page*p;
	int r=0;
	bool found=false;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end<=start))RET(EINVAL);
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		n=list_next(l);
		if(a->end<=start||a->start>=end)continue;
		/*
		 * Only the part the caller named changes. Without splitting,
		 * protecting one page in the middle of a region silently
		 * changed the protection of the whole region around it.
		 */
		if(a->start<start){
			if(unlikely((r=split_area_locked(mm,a,start))!=0))break;
			// carry on with the tail the split just created
			n=list_next(&a->node);
			continue;
		}
		if(a->end>end){
			if(unlikely((r=split_area_locked(mm,a,end))!=0))break;
			n=list_next(&a->node);
		}
		found=true;
		a->prot=prot;
		// re-map whatever is already backed with the new permissions
		for(va=a->start;va<a->end;va+=PAGE_SIZE){
			if(!(d=mmu_lookup_map_in(mm->root,va,&lvl)))continue;
			if(!d->valid||lvl!=3)continue;
			phys=ADDR_FROM_PAGE(d->page);
			p=phys_to_page(phys);
			if(!p&&!has_bit(a->flags,VM_PFNMAP))continue;
			mmu_map_virt_to_phy(
				mm->root,va,p?page_to_phys(p):phys,PAGE_SIZE,
				prot_to_type(prot),
				// a shared page stays read only whatever was asked for
				has_bit(a->flags,VM_COW)?
					prot_to_ro_flags(prot):
					prot_to_flags(prot)
			);
			arm_inv_tlb_page_el1(va);
		}
	}while((l=n));
	spinlock_unlock(&mm->lock);
	if(unlikely(r!=0))RET(r);
	/*
	 * Linux reports ENOMEM when the range is not mapped at all. Returning
	 * success used to tell a process its protection had been changed on
	 * memory that does not exist.
	 */
	if(unlikely(!found))RET(ENOMEM);
	return 0;
}

// move every backed page of a range to a new address, dropping the old one
static void move_pages(mm_struct*mm,vm_area*a,uintn_t from,uintn_t to,size_t len){
	uintn_t off;
	uint8_t lvl;
	table_desc*d;
	page*p;
	/*
	 * A page that is still shared copy-on-write has to stay read only at
	 * its new address too, otherwise the first write there would land in
	 * the page the other address space is still using without ever taking
	 * a permission fault.
	 */
	bool cow=has_bit(a->flags,VM_COW);
	if(has_bit(a->flags,VM_PFNMAP))return;
	for(off=0;off<len;off+=PAGE_SIZE){
		if(!(d=mmu_lookup_map_in(mm->root,from+off,&lvl))||!d->valid||lvl!=3){
			mm_swap_move(mm,from+off,to+off);
			continue;
		}
		if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
		/* The destination mapping owns a reference before it becomes visible. */
		if(unlikely(page_ref_inc(p)<=1))continue;
		if(mmu_map_virt_to_phy(
			mm->root,to+off,page_to_phys(p),PAGE_SIZE,
			prot_to_type(a->prot),
			cow?prot_to_ro_flags(a->prot):prot_to_flags(a->prot)
		)!=0){
			page_ref_dec(p);
			continue;
		}
		/* Drop the source reference only after its PTE is really gone. */
		if(mmu_unmap_virt(mm->root,from+off,PAGE_SIZE)==0)
			page_ref_dec(p);
		{
			mm_struct*owner=NULL;
			uintn_t owner_va=0;
			if(page_owner_read(p,&owner,&owner_va)&&
			   owner==mm&&owner_va==from+off)
				page_owner_set(p,mm,to+off);
		}
		arm_inv_tlb_page_el1(from+off);
		arm_inv_tlb_page_el1(to+off);
	}
}

uintn_t mm_remap_area(
	mm_struct*mm,
	uintn_t old_addr,size_t old_len,
	size_t new_len,bool may_move
){
	vm_area*a,copy;
	uintn_t addr;
	if(unlikely(!mm||old_len==0||new_len==0))return 0;
	old_addr=round_down(old_addr,PAGE_SIZE);
	old_len=round_up(old_len,PAGE_SIZE);
	new_len=round_up(new_len,PAGE_SIZE);
	if(unlikely(!(a=mm_find_area(mm,old_addr))))return 0;
	// take a copy, the region can be split or freed under us below
	copy=*a;
	// shrinking never has to move, just give the tail back
	if(new_len<=old_len){
		if(new_len<old_len)
			mm_unmap_area(mm,old_addr+new_len,old_len-new_len);
		return old_addr;
	}
	/*
	 * Growing in place needs the *whole* new tail to be free. Probing a
	 * single address was not enough: mm_map_area() starts by unmapping the
	 * range it is about to claim, so a neighbour a little further up was
	 * silently destroyed.
	 */
	if(mm_find_free_area(mm,old_addr+old_len,new_len-old_len)==old_addr+old_len){
		if(mm_map_area(
			mm,old_addr+old_len,new_len-old_len,
			copy.prot,copy.flags,copy.backing,
			copy.offset+(off_t)old_len
		)==0)return old_addr;
	}
	if(!may_move)return 0;
	// otherwise place it somewhere it fits and carry the pages across
	if(unlikely(!(addr=mm_find_free_area(mm,0,new_len))))return 0;
	if(unlikely(mm_map_area(
		mm,addr,new_len,copy.prot,copy.flags,copy.backing,copy.offset
	)!=0))return 0;
	if((a=mm_find_area(mm,old_addr)))move_pages(mm,a,old_addr,addr,old_len);
	mm_unmap_area(mm,old_addr,old_len);
	return addr;
}

static size_t reclaim_mm_locked(mm_struct*mm,size_t target,uint32_t modes){
	list*l;
	uintn_t va;
	uint8_t lvl;
	table_desc*d;
	page*p;
	size_t reclaimed=0;
	unsigned phase;
	for(phase=0;phase<2&&reclaimed<target;phase++){
		uint32_t mode=phase==0?MM_RECLAIM_FILE:MM_RECLAIM_SWAP;
		if(!has_bit(modes,mode))continue;
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
			if(mode==MM_RECLAIM_FILE){
				if(!a->backing||has_bit(a->prot,VM_WRITE)||
				   has_bit(a->flags,VM_PFNMAP))continue;
			}else if(!has_bit(a->flags,VM_ANON)||
			         has_bit(a->flags,VM_SHARED))continue;
			for(va=a->start;va<a->end&&reclaimed<target;va+=PAGE_SIZE){
				if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||
				   !d->valid||lvl!=3)continue;
				if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
				if(page_ref_read(p)!=1)continue;
				if(mode==MM_RECLAIM_SWAP&&
				   mm_swap_store(mm,va,page_to_virt(p))!=0)continue;
				if(mmu_unmap_virt(mm->root,va,PAGE_SIZE)!=0){
					if(mode==MM_RECLAIM_SWAP)mm_swap_discard(mm,va);
					continue;
				}
				arm_inv_tlb_page_el1(va);
				page_owner_clear(p,mm,va);
				if(page_ref_dec(p)==0)free_page(p);
				if(mm->mapped_pages>0)mm->mapped_pages--;
				if(mode==MM_RECLAIM_SWAP)mm->swapped_pages++;
				reclaimed++;
			}
		}while((l=list_next(l))&&reclaimed<target);
	}
	return reclaimed;
}

size_t mm_reclaim_address_space(mm_struct*mm,size_t target,uint32_t modes){
	size_t reclaimed;
	if(unlikely(!mm||!target))return 0;
	spinlock_lock(&mm->lock);
	reclaimed=reclaim_mm_locked(mm,target,modes);
	spinlock_unlock(&mm->lock);
	return reclaimed;
}

static size_t vma_shrinker_count(void*private){
	size_t total,available;
	(void)private;
	/* File mappings are unbounded; swap slots provide the anonymous bound. */
	total=mm_page_total_count();
	available=mm_swap_capacity()-mm_swap_used();
	return SIZE_MAX-total<available?SIZE_MAX:total+available;
}

static size_t vma_shrinker_scan(void*private,size_t target){
	task*tasks[128];
	mm_struct*mm;
	size_t i,n,reclaimed=0;
	unsigned phase;
	(void)private;
	n=task_snapshot_get(tasks,ARRAYLEN(tasks));
	for(phase=0;phase<2&&reclaimed<target;phase++){
		uint32_t mode=phase==0?MM_RECLAIM_FILE:MM_RECLAIM_SWAP;
		for(i=0;i<n&&reclaimed<target;i++){
			if(!(mm=task_mm_reclaim_begin(tasks[i])))continue;
			reclaimed+=mm_reclaim_address_space(mm,target-reclaimed,mode);
			task_mm_reclaim_end(mm);
		}
	}
	for(i=0;i<n;i++)task_put(tasks[i]);
	return reclaimed;
}

static mm_shrinker vma_shrinker={
	.name="user-vma",
	.count=vma_shrinker_count,
	.scan=vma_shrinker_scan,
};

static void vma_reclaim_init(void){
	int r=mm_shrinker_register(&vma_shrinker);
	if(r!=0)log_warn("register VMA shrinker failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(vma_reclaim_init);

int mm_migrate_user_page(mm_struct*mm,uintn_t addr){
	uint8_t lvl;
	table_desc*d;
	vm_area*a;
	page*old,*new;
	mm_struct*owner=NULL;
	uintn_t owner_va=0;
	uintn_t va=round_down(addr,PAGE_SIZE);
	int r;
	if(unlikely(!mm))RET(EINVAL);
	/* Active compaction makes the ordinary allocator avoid its target. */
	if(unlikely(!(new=alloc_pages_flags(0,MM_ALLOC_RESERVE))))RET(ENOMEM);
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,va);
	if(!a||!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid||lvl!=3||
	   !(old=phys_to_page(ADDR_FROM_PAGE(d->page)))||
	   !page_owner_read(old,&owner,&owner_va)||owner!=mm||owner_va!=va){
		spinlock_unlock(&mm->lock);
		free_page(new);
		RET(EAGAIN);
	}
	memcpy(page_to_virt(new),page_to_virt(old),PAGE_SIZE);
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(new),PAGE_SIZE,
		prot_to_type(a->prot),has_bit(a->flags,VM_COW)?
			prot_to_ro_flags(a->prot):prot_to_flags(a->prot)
	);
	if(unlikely(r!=0)){
		spinlock_unlock(&mm->lock);
		free_page(new);
		RET(r);
	}
	page_owner_set(new,mm,va);
	page_owner_clear(old,mm,va);
	spinlock_unlock(&mm->lock);
	arm_inv_tlb_page_el1(va);
	if(page_ref_dec(old)==0)free_page(old);
	return 0;
}

static bool block_uses_mm(uintn_t start,unsigned order,mm_struct*mm){
	uintn_t i,count=UL(1)<<order;
	for(i=0;i<count;i++){
		mm_struct*owner=NULL;
		if(page_owner_read(pfn_to_page(start+i),&owner,NULL)&&owner==mm)
			return true;
	}
	return false;
}

static bool block_mm_is_pinned(
	uintn_t start,unsigned order,mm_struct**pins,size_t count
){
	uintn_t i,n=UL(1)<<order;
	size_t j;
	for(i=0;i<n;i++){
		mm_struct*owner=NULL;
		if(!page_owner_read(pfn_to_page(start+i),&owner,NULL))continue;
		for(j=0;j<count;j++)if(pins[j]==owner)break;
		if(j==count)return false;
	}
	return true;
}

page*mm_compact_alloc(unsigned order,uint32_t alloc_flags){
	task*tasks[128];
	mm_struct*pins[128];
	uintn_t start,end,count,i;
	size_t n,j,k,pin_count;
	page*out=NULL;
	bool isolated;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	if(!mm_page_watermark_ok(
		mm_page_free_count(),order,MM_WMARK_MIN,alloc_flags
	))return NULL;
	count=UL(1)<<order;
	start=round_up(mem_map_start_pfn,count);
	end=mem_map_end_pfn-count;
	for(;start<=end;start+=count){
		if(!mm_page_compact_candidate(start,order))continue;
		isolated=true;
		memzero(pins,sizeof(pins));
		pin_count=0;
		n=task_snapshot_get(tasks,ARRAYLEN(tasks));
		for(j=0;j<n;j++){
			if(!tasks[j]->mm||!block_uses_mm(start,order,tasks[j]->mm))
				continue;
			for(k=0;k<pin_count;k++)if(pins[k]==tasks[j]->mm)break;
			if(k<pin_count)continue;
			if(!(pins[pin_count]=task_mm_reclaim_begin(tasks[j])))break;
			pin_count++;
		}
		if(j<n||!block_mm_is_pinned(start,order,pins,pin_count))goto release;
		for(i=0;i<count;i++){
			page*p=pfn_to_page(start+i);
			mm_struct*owner=NULL;
			uintn_t owner_va=0;
			if(!page_owner_read(p,&owner,&owner_va))continue;
			for(k=0;k<pin_count;k++)if(pins[k]==owner)break;
			if(k==pin_count||mm_migrate_user_page(owner,owner_va)!=0)break;
		}
		if(i==count)out=mm_page_compact_finish(start,order);
		else mm_page_compact_abort();
		isolated=false;
		release:
		if(isolated)mm_page_compact_abort();
		for(j=0;j<pin_count;j++)task_mm_reclaim_end(pins[j]);
		for(j=0;j<n;j++)task_put(tasks[j]);
		if(out)return out;
	}
	return NULL;
}

void mm_dump(mm_struct*mm){
	list*l;
	size_t i,n=0;
	struct{
		uintn_t start,end;
		uint32_t prot,flags;
		bool file;
	}snap[16];
	if(unlikely(!mm))return;
	// snapshot before logging, the logger allocates
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(n>=ARRAYLEN(snap))break;
		snap[n].start=a->start;
		snap[n].end=a->end;
		snap[n].prot=a->prot;
		snap[n].flags=a->flags;
		snap[n].file=a->backing!=NULL;
		n++;
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	for(i=0;i<n;i++)log_verb(
		"0x%012"FMT_HN"-0x%012"FMT_HN" %c%c%c %s",
		snap[i].start,snap[i].end,
		has_bit(snap[i].prot,VM_READ)?'r':'-',
		has_bit(snap[i].prot,VM_WRITE)?'w':'-',
		has_bit(snap[i].prot,VM_EXEC)?'x':'-',
		snap[i].file?"file":(has_bit(snap[i].flags,VM_ANON)?"anon":"")
	);
	log_verb("%"FMT_S" regions, %"FMT_S" pages mapped",n,mm->mapped_pages);
}
