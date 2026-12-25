/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"

#define MM_TEST_MADV_DONTFORK 10
#define MM_TEST_MADV_WIPEONFORK 18

void test_vmalloc(void){
	unsigned char*p;
	void *overflow;
	size_t i,pages=8,populated_before,cycle;
	uint64_t faults_before,faults_after;
	fault_info fi;
#ifdef CONFIG_MM_SELFTEST
	vmalloc_test_fault_alloc_can_block = true;
#endif
	overflow = vmalloc(SIZE_MAX);
	check(!overflow && errno == ENOMEM, "vmalloc rejects size rounding overflow");
	populated_before=vmalloc_populated();
	faults_before=mm_fault_count();
	if(!(p=vmalloc(pages*PAGE_SIZE))){
		check(false,"vmalloc a multi page region");
		return;
	}
	check(((uintn_t)p%PAGE_SIZE)==0,"vmalloc returns a page aligned address");
	check(
		(uintn_t)p>=VIRT_VMALLOC_START&&(uintn_t)p<VIRT_VMALLOC_END,
		"vmalloc returns an address inside the vmalloc window"
	);
	/*
	 * Nothing is mapped yet. Reserving may allocate one small bookkeeping
	 * object from the slab, so the raw page count can move by a page; what
	 * must be exactly zero is the number of *data* pages behind the range.
	 * That is the whole point of a fault driven vmalloc.
	 */
	check(vmalloc_populated()==populated_before,"reserving populates no pages");
	// touch one byte per page, each has to take exactly one fault
	for(i=0;i<pages;i++)p[i*PAGE_SIZE]=(unsigned char)(i+1);
#ifdef CONFIG_MM_SELFTEST
	check(vmalloc_test_fault_alloc_can_block,
	      "vmalloc fault allocation runs outside atomic context");
#endif
	faults_after=mm_fault_count();
	check(
		faults_after-faults_before==pages,
		"one fault populated each page"
	);
	check(
		vmalloc_populated()==populated_before+pages*PAGE_SIZE,
		"exactly one page was populated per touched page"
	);
	// write the whole range and read it back, the mapping must be real
	memset(p,0x3C,pages*PAGE_SIZE);
	for(i=0;i<pages*PAGE_SIZE;i++)if(p[i]!=0x3C)break;
	check(i==pages*PAGE_SIZE,"the populated range holds its contents");
	// touching an already populated page must not fault again
	faults_before=mm_fault_count();
	p[0]=0x11;
	check(mm_fault_count()==faults_before,"a populated page does not fault again");
	vfree(p);
	check(vmalloc_populated()==populated_before,"vfree released every populated page");
	for(cycle=0;cycle<2;cycle++){
		if(!(p=vmalloc(pages*PAGE_SIZE))){
			check(false,"repeat vmalloc cycle allocation");
			continue;
		}
		for(i=0;i<pages;i++)p[i*PAGE_SIZE]=(unsigned char)i;
		vfree(p);
		check(
			vmalloc_populated()==populated_before,
			"repeating the cycle releases every populated page"
		);
	}
	/*
	 * An address in the window that nobody reserved must be refused, so it
	 * still reaches the fatal path instead of being quietly populated.
	 */
	memzero(&fi,sizeof(fi));
	fi.addr=VIRT_VMALLOC_END-PAGE_SIZE;
	fi.kind=FAULT_TRANSLATION;
	check(!mm_vmalloc_fault(&fi),"an unreserved vmalloc address is not populated");
	// and a fault from user mode must never be served from this window
	if((p=vmalloc(PAGE_SIZE))){
		memzero(&fi,sizeof(fi));
		fi.addr=(uintn_t)p;
		fi.kind=FAULT_TRANSLATION;
		fi.user=true;
		check(!mm_vmalloc_fault(&fi),"a user fault is not served from vmalloc");
		// a permission fault is not ours either, only a missing translation
		fi.user=false;
		fi.kind=FAULT_PERMISSION;
		check(!mm_vmalloc_fault(&fi),"a permission fault is not served from vmalloc");
		vfree(p);
	}else check(false,"vmalloc a single page");
}

void test_vzalloc(void){
	unsigned char*p;
	size_t i,len=3*PAGE_SIZE;
	bool zero=true;
#ifdef CONFIG_MM_SELFTEST
	size_t before_reserved, before_populated;

	before_reserved = vmalloc_reserved();
	before_populated = vmalloc_populated();
	vmalloc_test_fault_alloc_fail = true;
	p = vzalloc(PAGE_SIZE);
	vmalloc_test_fault_alloc_fail = false;
	check(!p && errno == ENOMEM,
		"vzalloc propagates a vmalloc population failure");
	check(vmalloc_reserved() == before_reserved &&
		vmalloc_populated() == before_populated,
		"vzalloc releases a reservation after population failure");
#endif
	if(!(p=vzalloc(len))){
		check(false,"vzalloc");
		return;
	}
	for(i=0;i<len;i++)if(p[i]!=0)zero=false;
	check(zero,"vzalloc returns zeroed memory");
	vfree(p);
}

void test_vmalloc_many(void){
	void*p[8]={0};
	task*owner=task_current();
	size_t i,populated=owner->vmalloc_test_populated;
	size_t released=owner->vmalloc_test_released,expected=0;
	bool ok=true,distinct=true;
	// several live reservations must not overlap each other
	for(i=0;i<ARRAYLEN(p);i++){
		if(!(p[i]=vmalloc((i+1)*PAGE_SIZE))){
			ok=false;
			break;
		}
		memset(p[i],(int)i+1,(i+1)*PAGE_SIZE);
		expected+=i+1;
	}
	if(ok)for(i=0;i<ARRAYLEN(p);i++)
		if(*(unsigned char*)p[i]!=(unsigned char)(i+1))
			distinct=false;
	for(i=0;i<ARRAYLEN(p);i++)if(p[i])vfree(p[i]);
	/* Count only this task's vmalloc data pages, excluding shared slabs. */
	populated=owner->vmalloc_test_populated-populated;
	released=owner->vmalloc_test_released-released;
	check(ok,"several reservations coexist");
	check(distinct,"reservations do not overlap");
	check(populated==expected&&released==expected,
		"freeing them all conserves pages");
}

void test_vmap_phys_zero(void){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t before=vmalloc_reserved();
	void*a,*b,*conflict;
	check(
		vmap_phys_zero(PAGE_SIZE-1,MEM_MMIO,flags)==NULL,
		"physical-zero alias rejects an unaligned length"
	);
	check(
		mm_map_kernel_phy_mem(PAGE_SIZE-1,SIZE_MAX,MEM_MMIO,flags)==0&&errno==ERANGE,
		"physical mapping rejects a length alignment overflow"
	);
	a=vmap_phys_zero(PAGE_SIZE,MEM_MMIO,flags);
	check(a!=NULL,"vmap aliases the physical zero page");
	if(!a)return;
	check(mm_virt_to_phys((uintn_t)a)==0,"the alias translates to physical zero");
	check(mm_virt_to_phys(0)==UINTN_MAX,"the null-address guard remains unmapped");
	b=vmap_phys_zero(PAGE_SIZE,MEM_MMIO,flags);
	check(b==a,"an exact physical-zero alias is shared");
	conflict=vmap_phys_zero(PAGE_SIZE,MEM_KERNEL,flags);
	check(
		!conflict&&errno==EADDRINUSE,
		"a conflicting physical-zero alias is rejected"
	);
	if(conflict)vfree(conflict);
	if(b)vfree(b);
	check(
		mm_virt_to_phys((uintn_t)a)==0,
		"the shared physical-zero alias survives one release"
	);
	vfree(a);
	check(
		mm_virt_to_phys((uintn_t)a)==UINTN_MAX,
		"the final release unmaps the physical-zero alias"
	);
	check(vmalloc_reserved()==before,"physical-zero alias accounting returns to its baseline");
}

void test_vma(void){
	mm_struct*mm;
	vm_area*a;
	uintn_t base=0x10000000,addr;
	unsigned char buff[64];
	if(!(mm=mm_new())){
		check(false,"create an address space");
		return;
	}
	check(mm->root!=NULL,"the address space has its own page table");
	// declaring a region must not map anything yet
	check(mm_map_area(mm,base,4*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"declare a region");
	check(mm->mapped_pages==0,"declaring a region maps no pages");
	check((a=mm_find_area(mm,base))!=NULL,"the region is found by address");
	check(a&&a->start==base,"the region starts where it was asked to");
	check(mm_find_area(mm,base+4*PAGE_SIZE)==NULL,"nothing is found past the end");
	check(mm_find_area(mm,base-PAGE_SIZE)==NULL,"nothing is found before the start");
	// writing through the kernel populates it a page at a time
	memset(buff,0x7E,sizeof(buff));
	check(mm_write_user(mm,base+PAGE_SIZE+8,buff,sizeof(buff))==0,"write into the region");
	check(mm->mapped_pages==1,"only the touched page was populated");
	// and reading it back has to see the same bytes
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(mm,buff,base+PAGE_SIZE+8,sizeof(buff))==0,"read it back");
	check(buff[0]==0x7E&&buff[63]==0x7E,"the contents survived");
	{
		uint32_t value=0x5A3CC3A5U,readback=0;

		check(mm_copy_to_user(mm,base,&value,sizeof(value))==0,"seed a read only page");
		check(mm_protect_area(mm,base,PAGE_SIZE,VM_READ)==0,"protect page as read only");
		check(mm_zero_user(mm,base,sizeof(value))==EFAULT,"mm_zero_user rejects read only");
		check(
			mm_write_user(mm,base,&value,sizeof(value))==EFAULT,
			"mm_write_user rejects read only"
		);
		check(
			mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&readback==value,
			"rejected user writes preserve page contents"
		);
		uintn_t write_only = base + 8 * PAGE_SIZE;

		readback = 0;
		check(
			mm_map_area(
				mm, write_only, PAGE_SIZE, VM_WRITE,
				VM_PRIVATE | VM_ANON, NULL, 0
			) == 0,
			"declare an anonymous write-only mapping"
		);
		check(
			mm_write_user(mm, write_only, &value, sizeof(value)) == 0,
			"write data to an anonymous write-only mapping"
		);
		check(
			mm_copy_from_user(
				mm, &readback, write_only, sizeof(readback)
			) == 0 && readback == value,
			"mm_copy_from_user reads an anonymous write-only mapping"
		);
		{
			static const char expected[] = "write-only";
			char copied[sizeof(expected)] = {0};

			check(
				mm_write_user(mm, write_only, expected, sizeof(expected)) == 0,
				"write a string into an anonymous write-only mapping"
			);
			check(
				mm_copy_str_from_user(
					mm, copied, write_only, sizeof(copied)
				) == 0 && memcmp(copied, expected, sizeof(expected)) == 0,
				"mm_copy_str_from_user reads an anonymous write-only mapping"
			);
		}
	}
	// a region that was never declared has to be refused, not populated
	check(mm_copy_from_user(mm,buff,base+64*PAGE_SIZE,8)!=0,"reading an undeclared address fails");
	check(mm_copy_to_user(mm,base+64*PAGE_SIZE,buff,8)!=0,"writing an undeclared address fails");
	// a kernel address must never be accepted as a user pointer
	check(mm_copy_from_user(mm,buff,VIRT_KERNEL_START,8)!=0,"a kernel address is not a user pointer");
	// splitting: punch a hole in the middle and check both halves survive
	check(mm_unmap_area(mm,base+PAGE_SIZE,PAGE_SIZE)==0,"punch a hole");
	check(mm_find_area(mm,base)!=NULL,"the head survives the hole");
	check(mm_find_area(mm,base+PAGE_SIZE)==NULL,"the hole itself is gone");
	check(mm_find_area(mm,base+2*PAGE_SIZE)!=NULL,"the tail survives the hole");
	check(!mm_map_area_unmapped(mm,0,PAGE_SIZE,VM_READ,
		VM_PRIVATE|VM_ANON,NULL,0,&addr),"allocate a free area atomically");
	check(addr!=0&&(addr%PAGE_SIZE)==0,"the new area is page aligned");
	check(mm_find_area(mm,addr)!=NULL,"the new area is already reserved");
	check(mm_map_area_unmapped(mm,addr,PAGE_SIZE,VM_READ,
		VM_PRIVATE|VM_ANON|VM_FIXED,NULL,0,&addr)==EEXIST,
		"exact allocation never replaces an occupied range");
	/*
	 * Tearing the address space down has to give its data pages back. The
	 * page tables that described them come back too, but they were not
	 * counted as mapped, so compare against the pages that were. Both
	 * samples are taken with no logging in between, because the logger
	 * allocates.
	 */
	{
		size_t mapped=mm->mapped_pages;
		size_t before=mm_page_free_count(),after;
		mm_unref(mm);
		after=mm_page_free_count();
		check(
			after>=before+mapped,
			"releasing an address space frees its data pages"
		);
	}
}

void test_user_fault_paths(void){
	fault_info fi;
	task*current=task_current();
	mm_struct*mm=NULL,*saved=NULL;
	uintn_t base=0x3e000000;
	uint64_t events;
	bool handled=false,attached=false;
	// with no current user task there is nothing for a user fault to hit
	memzero(&fi,sizeof(fi));
	fi.addr=0x10000000;
	fi.kind=FAULT_TRANSLATION;
	fi.user=true;
	check(!mm_user_fault(&fi),"a user fault with no address space is refused");
	// a kernel fault is never served by the user path
	fi.user=false;
	check(!mm_user_fault(&fi),"a kernel fault is not served by the user path");
	if(!current||!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0){
		check(false,"create an address space for the fault OOM test");
		goto out;
	}
	saved=current->mm;
	mm_test_attach(current,mm_ref(mm));
	attached=true;
	fi=(fault_info){.addr=base,.kind=FAULT_TRANSLATION,.user=true};
	events=oom_event_count();
	mm_user_fault_test_force_oom(true);
	handled=mm_user_fault(&fi);
	mm_user_fault_test_force_oom(false);
	mm_test_attach(current,saved);
	attached=false;
	mm_unref(mm);
	check(
		handled&&oom_event_count()==events+1&&mm->mapped_pages==0,
		"an out-of-memory page fault invokes the OOM handler"
	);
	out:
	mm_user_fault_test_force_oom(false);
	if(attached){
		mm_test_attach(current,saved);
		mm_unref(mm);
	}
	if(mm)mm_unref(mm);
	if(current){
		mm_struct*none=mm_new();
		if(!none||mm_map_area(
			none,base,PAGE_SIZE,0,VM_PRIVATE|VM_ANON,NULL,0
		)!=0){
			check(false,"create a PROT_NONE mapping for user fault checks");
		}else{
			mm_struct*previous=current->mm;
			mm_test_attach(current,mm_ref(none));
			fi=(fault_info){.addr=base,.kind=FAULT_TRANSLATION,.user=true};
			bool handled_none=mm_user_fault(&fi);
			bool populated=none->mapped_pages!=0;
			mm_test_attach(current,previous);
			check(!handled_none&&!populated,
				"a PROT_NONE read fault is refused without population");
		}
		if(none)mm_unref(none);
		mm_struct *write_only = mm_new();
		mm_struct *previous;
		intn_t mapped;
		bool handled_write_only;

		if (!write_only) {
			check(false, "create an anonymous write-only mapping for read faults");
		} else {
			previous = current->mm;
			mm_test_attach(current,mm_ref(write_only));

			mapped = syscall_dispatch(
				SYS_mmap, base, PAGE_SIZE, PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, 0, 0
			);
			if (mapped == (intn_t)base) {
				fi = (fault_info) {
					.addr = base,
					.kind = FAULT_TRANSLATION,
					.user = true,
				};
				handled_write_only = mm_user_fault(&fi);
				check(
					handled_write_only && write_only->mapped_pages == 1,
					"mmap(PROT_WRITE) read faults populate an anonymous mapping"
				);
			} else {
				check(false, "map anonymous write-only memory for read faults");
			}

			mm_test_attach(current,previous);
			mm_unref(write_only);
			mm_unref(write_only);
		}
	}
}

void test_vma_area_lock_lifetime(void){
	task*current=task_current();
	mm_struct*mm=NULL,*saved=NULL;
	uintn_t base=0x3d000000;
	size_t unlocked;
	intn_t result;
	bool attached=false;
	if(!current||!(mm=mm_new())||mm_map_area(
		mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0){
		check(false,"create an address space for VMA lookup lifetime checks");
		goto out;
	}
	saved=current->mm;
	mm_test_attach(current,mm_ref(mm));
	attached=true;
	mm_vma_test_track_area_accesses(mm,true);
	result=syscall_dispatch(SYS_madvise,base,2*PAGE_SIZE,10,0,0,0);
	unlocked=mm_vma_test_unlocked_area_accesses();
	mm_vma_test_track_area_accesses(mm,false);
	check(
		result==0&&!unlocked,
		"madvise reads every VMA while holding mm->lock"
	);
	mm_vma_test_track_area_accesses(mm,true);
	result=syscall_dispatch(SYS_msync,base,2*PAGE_SIZE,4,0,0,0);
	unlocked=mm_vma_test_unlocked_area_accesses();
	mm_vma_test_track_area_accesses(mm,false);
	check(result==0&&!unlocked,"msync reads every VMA while holding mm->lock");
	mm_vma_test_track_area_accesses(mm,true);
	result=mm_lock_area(mm,base,2*PAGE_SIZE,true,true);
	unlocked=mm_vma_test_unlocked_area_accesses();
	mm_vma_test_track_area_accesses(mm,false);
	check(result==0&&!unlocked,"mlock population does not retain unlocked VMA pointers");
	mm_vma_test_track_area_accesses(mm,true);
	result=mm_populate_area(mm,base,2*PAGE_SIZE);
	unlocked=mm_vma_test_unlocked_area_accesses();
	mm_vma_test_track_area_accesses(mm,false);
	check(result==0&&!unlocked,"madvise population does not retain unlocked VMA pointers");
	mm_vma_test_track_area_accesses(mm,true);
	result=mm_lock_all(mm,true,false,true,false);
	unlocked=mm_vma_test_unlocked_area_accesses();
	mm_vma_test_track_area_accesses(mm,false);
	check(result==0&&!unlocked,"mlockall population does not retain unlocked VMA pointers");
	out:
	mm_vma_test_track_area_accesses(mm,false);
	if(attached){
		mm_test_attach(current,saved);
		mm_unref(mm);
	}
	if(mm)mm_unref(mm);
}

void test_mlock_range_scope(void){
	mm_struct*mm=mm_new();
	uintn_t base=0x3c000000;
	vm_area*a;
	bool attached=false,first=false,middle=false,last=false;
	task*current=task_current();
	mm_struct*saved=current?current->mm:NULL;
	if(!current||!mm||mm_map_area(mm,base,3*PAGE_SIZE,
		VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0){
		check(false,"create a multi-page mapping for mlock range scope");
		if(mm)mm_unref(mm);
		return;
	}
	current->mm=mm_ref(mm),attached=true;
	check(mm_lock_area(mm,base+PAGE_SIZE,PAGE_SIZE,true,false)==0,
		"mlock a single page inside a VMA");
	spinlock_lock(&mm->lock);
	a=mm_find_area_locked(mm,base);
	first=a&&!(a->flags&VM_LOCKED);
	a=mm_find_area_locked(mm,base+PAGE_SIZE);
	middle=a&&has_bit(a->flags,VM_LOCKED);
	a=mm_find_area_locked(mm,base+2*PAGE_SIZE);
	last=a&&!(a->flags&VM_LOCKED);
	spinlock_unlock(&mm->lock);
	check(first&&middle&&last,
		"mlock changes only the requested VMA range");
	check(mm_lock_area(mm,base,3*PAGE_SIZE,true,false)==0,
		"lock the complete mapping before munlock scope check");
	check(mm_lock_area(mm,base+PAGE_SIZE,PAGE_SIZE,false,false)==0,
		"munlock a single page inside a locked VMA");
	spinlock_lock(&mm->lock);
	a=mm_find_area_locked(mm,base);
	first=a&&has_bit(a->flags,VM_LOCKED);
	a=mm_find_area_locked(mm,base+PAGE_SIZE);
	middle=a&&!(a->flags&VM_LOCKED);
	a=mm_find_area_locked(mm,base+2*PAGE_SIZE);
	last=a&&has_bit(a->flags,VM_LOCKED);
	spinlock_unlock(&mm->lock);
	check(first&&middle&&last,
		"munlock changes only the requested VMA range");
	if(attached)current->mm=saved,mm_unref(mm);
	mm_unref(mm);
}

void test_brk_no_replace(void){
	task*current=task_current();
	mm_struct*mm=NULL,*saved=NULL;
	vm_area*area;
	uintn_t base=0x3e000000;
	intn_t result;
	bool attached=false,blocker_preserved,break_unchanged;
	if(!current||!(mm=mm_new())||mm_map_area(
		mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_EXEC,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0){
		check(false,"create an address space with a mapping above brk");
		goto out;
	}
	mm->brk_start=base;
	mm->brk_end=base;
	saved=current->mm;
	mm_test_attach(current,mm_ref(mm));
	attached=true;
	result=syscall_dispatch(SYS_brk,base+2*PAGE_SIZE,0,0,0,0,0);
	spinlock_lock(&mm->lock);
	area=mm_find_area_locked(mm,base+PAGE_SIZE);
	blocker_preserved=area&&area->start==base+PAGE_SIZE&&
		area->end==base+2*PAGE_SIZE&&area->prot==(VM_READ|VM_EXEC)&&
		has_bit(area->flags,VM_PRIVATE)&&has_bit(area->flags,VM_ANON);
	break_unchanged=mm->brk_end==base;
	spinlock_unlock(&mm->lock);
	check(
		result==(intn_t)base&&break_unchanged&&blocker_preserved,
		"brk growth fails without replacing an existing mapping"
	);
	out:
	if(attached){
		mm_test_attach(current,saved);
		mm_unref(mm);
	}
	if(mm)mm_unref(mm);
}

void test_shared_anon_fork(void){
	task*current=task_current();
	mm_struct*parent=NULL,*child=NULL,*saved=NULL;
	uintn_t base=0x3f000000;
	uint32_t parent_value=0x12345678,child_value=0x87654321,readback=0;
	intn_t result;
	int error;
	bool attached=false;
	if(!current||!(parent=mm_new())){
		check(false,"create an address space for shared anonymous mapping");
		goto out;
	}
	saved=current->mm;
	mm_test_attach(current,mm_ref(parent));
	attached=true;
	result=syscall_dispatch(
		SYS_mmap,base,PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_FIXED|MAP_SHARED|MAP_ANONYMOUS,0,0
	);
	check(result==(intn_t)base,"map shared anonymous memory at a fixed address");
	if(result!=(intn_t)base)goto out;
	child=mm_clone(parent);
	check(child!=NULL,"clone shared anonymous memory before first touch");
	if(!child)goto out;
	error=mm_write_user(parent,base,&parent_value,sizeof(parent_value));
	check(!error,"write the shared anonymous page after clone");
	if(error)goto out;
	error=mm_copy_from_user(child,&readback,base,sizeof(readback));
	check(
		!error&&readback==parent_value,
		"the child sees a shared anonymous page first touched by its parent"
	);
	if(error||readback!=parent_value)goto out;
	error=mm_write_user(child,base,&child_value,sizeof(child_value));
	check(!error,"write the shared anonymous page from the child");
	if(error)goto out;
	readback=0;
	error=mm_copy_from_user(parent,&readback,base,sizeof(readback));
	check(
		!error&&readback==child_value,
		"the parent sees child writes to a shared anonymous page"
	);
	out:
	if(attached){
		mm_test_attach(current,saved);
		mm_unref(parent);
	}
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
}

static void test_mm_clone_sparse(void){
	mm_struct*parent=mm_new(),*child=NULL;
	uintn_t base=0x20000000;
	size_t span=(size_t)1<<(WORD_SIZE==8?35:28);
	unsigned char byte;
	if(!parent){check(false,"sparse clone: create the parent");return;}
	if(mm_map_area(parent,base,span,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)){
		check(false,"sparse clone: reserve the large region");goto out;
	}
	for(unsigned i=0;i<4;i++){
		byte=(unsigned char)(i+1);
		if(mm_write_user(parent,base+i*(span/4),&byte,1)){
			check(false,"sparse clone: populate separated pages");goto out;
		}
	}
	child=mm_clone(parent);
	if(!child){check(false,"sparse clone: copy the address space");goto out;}
	check(mm_mapped_pages(child)==4,"sparse clone shares exactly the populated pages");
	check(child->clone_walk_steps<=16*(PAGE_SIZE/sizeof(table_desc)),
		"sparse clone walks populated page tables instead of every reserved page");
	check(mm_lock_area(parent,base,span+PAGE_SIZE,true,false)==ENOMEM&&
		parent->lock_validation_steps==2,
		"oversized mlock rejects the hole with two area lookups instead of a page walk");
	check(!mm_locked_pages(parent),"failed mlock validation leaves the populated pages unlocked");
	for(unsigned i=0;i<4;i++){
		byte=0;
		check(!mm_copy_from_user(child,&byte,base+i*(span/4),1)&&byte==i+1,
			"sparse clone preserves every separated page");
	}
out:
	if(child)mm_unref(child);
	mm_unref(parent);
}

// a clone leaves the I-cache alone for code its parent cannot write, and for no other page
static void test_mm_clone_exec(void){
	static const struct{int prot,final;size_t synced;}areas[]={
		{VM_READ|VM_WRITE,VM_READ|VM_EXEC,1},
		{VM_READ|VM_WRITE|VM_EXEC,VM_READ|VM_WRITE|VM_EXEC,0},
		{VM_READ|VM_WRITE,VM_READ,0},
	};
	const uintn_t base=0x20000000;
	const uint32_t value=0x5A3CC3A5U;
	for(size_t i=0;i<ARRAY_SIZE(areas);i++){
		mm_struct*parent=mm_new(),*child=NULL;
		if(!parent||mm_map_area(parent,base,PAGE_SIZE,areas[i].prot,VM_PRIVATE|VM_ANON,NULL,0)||
			mm_write_user(parent,base,&value,sizeof(value))||
			mm_protect_area(parent,base,PAGE_SIZE,areas[i].final)||!(child=mm_clone(parent)))
			check(false,"clone of code: copy a written page");
		else{
			check(mm_mapped_pages(child)==1,"clone of code: the page is shared");
			check(child->clone_exec_synced==areas[i].synced,
				"clone of code: only what the parent can run and not write needs no I-cache work");
		}
		if(child)mm_unref(child);
		if(parent)mm_unref(parent);
	}
}

static page*clone_test_page(mm_struct*mm,uintn_t va){
	uint8_t level;
	table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
	return d&&level==MMU_LAST_LEVEL?phys_to_page(ADDR_FROM_PAGE(d->page)):NULL;
}

#define CLONE_TEST_PAGES 200
#define CLONE_TEST_HOLE(i) ((i)%50==49)

// runs of pages that end at a hole, at the end of a table and at the most one takes
static void test_mm_clone_runs(void){
	mm_struct*parent=mm_new(),*child=NULL;
	const uintn_t base=0x20000000+MMU_BLOCK_SIZE(MMU_LAST_LEVEL-1)-120*PAGE_SIZE;
	unsigned same=0,shared=0,apart=0,alone=0,kept=0;
	size_t pages;
	page*broken;
	if(!parent||mm_map_area(parent,base,CLONE_TEST_PAGES*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)){
		check(false,"clone of runs: declare a region");
		goto out;
	}
	for(unsigned i=0;i<CLONE_TEST_PAGES;i++)if(!CLONE_TEST_HOLE(i)&&mm_write_user(parent,base+i*PAGE_SIZE,&i,sizeof(i))){
		check(false,"clone of runs: fill the region");
		goto out;
	}
	pages=mm_mapped_pages(parent);
	// one page nobody may take a reference on, in the middle of a run
	if(!(broken=clone_test_page(parent,base+130*PAGE_SIZE))){
		check(false,"clone of runs: find a page of the parent");
		goto out;
	}
	// not every architecture counts the mappings of a page
	uint32_t mapped=broken->user_mappings;
	int refs=broken->refcount;
	broken->refcount=0;
	child=mm_clone(parent);
	broken->refcount=refs;
	check(!child,"clone of runs: a page that cannot be shared fails the clone");
	if(child){
		mm_unref(child);
		child=NULL;
	}
	for(unsigned i=0,value;i<CLONE_TEST_PAGES;i++){
		if(CLONE_TEST_HOLE(i))continue;
		page*p=clone_test_page(parent,base+i*PAGE_SIZE);
		if(p&&p->refcount==1&&p->user_mappings==mapped)alone++;
		if(!mm_copy_from_user(parent,&value,base+i*PAGE_SIZE,sizeof(value))&&value==i&&
			!mm_write_user(parent,base+i*PAGE_SIZE,&i,sizeof(i))&&clone_test_page(parent,base+i*PAGE_SIZE)==p)kept++;
	}
	check(alone==pages,"clone of runs: a failed one leaves no reference or mapping behind");
	check(kept==pages,"clone of runs: and the parent writes the same pages as before");
	if(!(child=mm_clone(parent))){
		check(false,"clone of runs: copy the address space");
		goto out;
	}
	check(mm_mapped_pages(child)==pages,"clone of runs: every page is shared and no hole filled");
	for(unsigned i=0,value,next;i<CLONE_TEST_PAGES;i++){
		uintn_t va=base+i*PAGE_SIZE;
		page*p=clone_test_page(parent,va);
		if(CLONE_TEST_HOLE(i)){
			if(p||clone_test_page(child,va))check(false,"clone of runs: a hole stays one");
			continue;
		}
		if(p&&p==clone_test_page(child,va)&&p->refcount==2&&p->user_mappings==2*mapped)shared++;
		if(!mm_copy_from_user(child,&value,va,sizeof(value))&&value==i)same++;
		next=~i;
		if(!mm_write_user(parent,va,&next,sizeof(next))&&!mm_copy_from_user(child,&value,va,sizeof(value))&&
			value==i&&clone_test_page(parent,va)!=p&&clone_test_page(child,va)==p)apart++;
	}
	check(same==pages,"clone of runs: the child sees each page of its parent at its own address");
	check(shared==pages,"clone of runs: each page counts both of its users");
	check(apart==pages,"clone of runs: a write of the parent to any page is not seen by the child");
out:
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
}

static void test_page_runs(void){
	enum{PAGES=70};
	static page*all[PAGES],*run[PAGES];
	const uintn_t va=0x20000000;
	mm_struct*owner=mm_new();
	unsigned made=0,right=0;
	while(made<PAGES&&(all[made]=alloc_pages(0)))made++;
	if(!owner||made<PAGES){
		check(false,"page runs: allocate the pages");
		goto out;
	}
	for(unsigned i=0;i<PAGES;i++)page_owner_set(run[i]=all[i],owner,va+i*PAGE_SIZE);
	check(page_share_run(all,PAGES)==PAGES,"page runs: every page gets one more user");
	for(unsigned i=0;i<PAGES;i++)if(all[i]->refcount==2&&!page_owner_peek(all[i],NULL,NULL))right++;
	check(right==PAGES,"page runs: and nobody has it alone any more");
	all[40]->refcount=0;
	check(page_share_run(all,PAGES)==40&&all[39]->refcount==3&&all[41]->refcount==2,"page runs: a page that is free ends the run");
	all[40]->refcount=2;
	for(unsigned i=0;i<40;i++)page_ref_dec(all[i]);
	// the last is of somebody else, and one of the others is not a page to count
	page_owner_set(all[0],owner,va);
	page_owner_set(all[PAGES-1],owner,va);
	run[1]=NULL;
	page_drop_run(run,PAGES,owner,va);
	right=0;
	for(unsigned i=0;i<PAGES;i++)if(!run[i]&&all[i]->refcount==(i==1?2:1))right++;
	check(right==PAGES,"page runs: a page with a user left is not one to free");
	check(!page_owner_peek(all[0],NULL,NULL)&&page_owner_peek(all[PAGES-1],NULL,NULL),
		"page runs: only the owner at that address lets go of a page");
	page_owner_set(all[PAGES-1],NULL,0);
	page_ref_dec(all[1]);
	// the same page twice, as a run over a page mapped at two addresses has it
	page_ref_inc(all[0]);
	run[0]=run[1]=all[0];
	page_drop_run(run,2,owner,va);
	check(!run[0]&&run[1]==all[0]&&!all[0]->refcount,"page runs: a page there twice is one to free once");
	all[0]->refcount=1;
out:
	while(made)free_page(all[--made]);
	if(owner)mm_unref(owner);
}

void test_mm_clone(void){
	mm_struct*parent,*child;
	uintn_t base=0x20000000;
	unsigned char buff[16];
	size_t pages;
	if(!(parent=mm_new())){
		check(false,"clone: create the parent address space");
		return;
	}
	check(mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"clone: declare a region");
	memset(buff,0xA1,sizeof(buff));
	check(mm_write_user(parent,base,buff,sizeof(buff))==0,"clone: fill the parent");
	pages=mm_mapped_pages(parent);
	if(!(child=mm_clone(parent))){
		check(false,"clone an address space");
		mm_unref(parent);
		return;
	}
	// the child starts with the same regions and the same pages, shared
	check(mm_find_area(child,base)!=NULL,"the child inherits the region");
	check(mm_mapped_pages(child)==pages,"the child inherits the mapped pages");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(child,buff,base,sizeof(buff))==0,"read the child's copy");
	check(buff[0]==0xA1,"the child sees the parent's data");
	/*
	 * Writing through the kernel has to break the sharing just as a user
	 * store would, otherwise the parent would see the child's write. That
	 * was a real bug: the kernel alias bypassed the read only mapping.
	 */
	memset(buff,0x5C,sizeof(buff));
	check(mm_write_user(child,base,buff,sizeof(buff))==0,"write into the child");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(parent,buff,base,sizeof(buff))==0,"read the parent back");
	check(buff[0]==0xA1,"the parent is unchanged by the child's write");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(child,buff,base,sizeof(buff))==0,"read the child back");
	check(buff[0]==0x5C,"the child kept its own write");
	// and unmapping in one must not disturb the other
	check(mm_unmap_area(child,base,PAGE_SIZE)==0,"unmap in the child");
	check(mm_find_area(parent,base)!=NULL,"the parent's region survives");
	mm_unref(child);
	check(mm_copy_from_user(parent,buff,base,sizeof(buff))==0,"the parent outlives the child");
	mm_unref(parent);
	test_mm_clone_sparse();
	test_mm_clone_exec();
	test_page_runs();
	test_mm_clone_runs();
}

void test_madvise_fork_range(void){
	task*current=task_current();
	mm_struct*parent=NULL,*child=NULL,*saved=NULL;
	uintn_t dontfork=0x24000000,wipeonfork=0x24010000;
	unsigned char dont_values[3]={0x11,0x22,0x33};
	unsigned char wipe_values[3]={0x44,0x55,0x66},out=0;
	intn_t result;
	bool attached=false;
	if(!current||!(parent=mm_new())){
		check(false,"create an address space for range-limited fork advice");
		goto out;
	}
	if(mm_map_area(parent,dontfork,3*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_map_area(parent,wipeonfork,3*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)!=0){
		check(false,"map private anonymous ranges for fork advice");
		goto out;
	}
	for(size_t i=0;i<3;i++)if(
		mm_copy_to_user(parent,dontfork+i*PAGE_SIZE,&dont_values[i],1)!=0||
		mm_copy_to_user(parent,wipeonfork+i*PAGE_SIZE,&wipe_values[i],1)!=0
	){
		check(false,"populate private anonymous ranges for fork advice");
		goto out;
	}
	check(true,"populate private anonymous ranges for fork advice");
	saved=current->mm;
	mm_test_attach(current,mm_ref(parent));
	attached=true;
	result=syscall_dispatch(SYS_madvise,dontfork+PAGE_SIZE,PAGE_SIZE,
		MM_TEST_MADV_DONTFORK,0,0,0);
	check(result==0,"advise one page to be omitted from the child");
	result=syscall_dispatch(SYS_madvise,wipeonfork+PAGE_SIZE,PAGE_SIZE,
		MM_TEST_MADV_WIPEONFORK,0,0,0);
	check(result==0,"advise one page to be zeroed in the child");
	mm_test_attach(current,saved);
	mm_unref(parent);
	attached=false;
	child=mm_clone(parent);
	if(!child){
		check(false,"clone after range-limited fork advice");
		goto out;
	}
	check(mm_find_area(child,dontfork)!=NULL,
		"MADV_DONTFORK preserves mappings before the advised page");
	check(mm_find_area(child,dontfork+PAGE_SIZE)==NULL,
		"MADV_DONTFORK omits only the advised page");
	check(mm_find_area(child,dontfork+2*PAGE_SIZE)!=NULL,
		"MADV_DONTFORK preserves mappings after the advised page");
	check(mm_find_area(child,wipeonfork)!=NULL,
		"MADV_WIPEONFORK preserves mappings before the advised page");
	check(mm_find_area(child,wipeonfork+PAGE_SIZE)!=NULL,
		"MADV_WIPEONFORK keeps the advised mapping in the child");
	check(mm_find_area(child,wipeonfork+2*PAGE_SIZE)!=NULL,
		"MADV_WIPEONFORK preserves mappings after the advised page");
	check(mm_copy_from_user(child,&out,wipeonfork,1)==0&&out==wipe_values[0],
		"MADV_WIPEONFORK preserves data before its range");
	out=0;
	check(mm_copy_from_user(child,&out,wipeonfork+PAGE_SIZE,1)==0&&!out,
		"MADV_WIPEONFORK zeroes data in its range");
	out=0;
	check(mm_copy_from_user(child,&out,wipeonfork+2*PAGE_SIZE,1)==0&&
		out==wipe_values[2],"MADV_WIPEONFORK preserves data after its range");
out:
	if(attached){
		mm_test_attach(current,saved);
		mm_unref(parent);
	}
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
}

void test_mm_protect_remap(void){
	mm_struct*mm;
	vm_area*a;
	uintn_t base=0x30000000,moved;
	unsigned char buff[16];
	if(!(mm=mm_new())){
		check(false,"protect: create an address space");
		return;
	}
	check(mm_map_area(mm,base,4*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"protect: declare a region");
	// changing part of a range has to split it, leaving the rest alone
	check(mm_protect_area(mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ)==0,"protect the middle page");
	check((a=mm_find_area(mm,base+PAGE_SIZE))!=NULL,"the protected page still exists");
	check(a&&a->prot==VM_READ,"the protected page is read only");
	check((a=mm_find_area(mm,base))!=NULL,"the head survives");
	check(a&&(a->prot&VM_WRITE),"the head is still writable");
	check((a=mm_find_area(mm,base+2*PAGE_SIZE))!=NULL,"the tail survives");
	check(a&&(a->prot&VM_WRITE),"the tail is still writable");
	// a range nobody declared cannot be protected
	check(mm_protect_area(mm,base+64*PAGE_SIZE,PAGE_SIZE,VM_READ)!=0,"protecting an undeclared range fails");
	// growing in place, with data that has to survive the move
	memset(buff,0x3B,sizeof(buff));
	check(mm_write_user(mm,base+2*PAGE_SIZE,buff,sizeof(buff))==0,"fill the tail");
	moved=mm_remap_area(mm,base+2*PAGE_SIZE,PAGE_SIZE,2*PAGE_SIZE,true);
	check(moved!=0&&(moved%PAGE_SIZE)==0,"remap returns a page aligned address");
	if(moved){
		memzero(buff,sizeof(buff));
		check(mm_copy_from_user(mm,buff,moved,sizeof(buff))==0,"read the remapped range");
		check(buff[0]==0x3B,"remap carried the contents across");
		check(mm_find_area(mm,moved+PAGE_SIZE)!=NULL,"the remapped range really grew");
	}
	// shrinking must release the tail
	check(mm_remap_area(mm,base,2*PAGE_SIZE,PAGE_SIZE,false)==base,"shrink in place");
	check(mm_find_area(mm,base)!=NULL,"the kept part survives the shrink");
	check(mm_find_area(mm,base+PAGE_SIZE)==NULL,"the dropped part is gone");
	mm_unref(mm);
}

void test_mempolicy_node_mask(void){
	mm_struct*mm=mm_new();
	uintn_t base=0x11000000;
	uint64_t user_mask[5]={0};
	nodemask_t nodes;
	if(!mm){
		check(false,"mempolicy node-mask test creates an address space");
		return;
	}
	check(!mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	),"mempolicy node-mask test maps writable user memory");
	user_mask[3]=UINT64_C(1)<<63;
	check(
		!mm_copy_to_user(mm,base,user_mask,sizeof(user_mask))&&
		!mempolicy_get_nodes(mm,base,257,&nodes)&&nodemask_test(&nodes,255),
		"the highest supported node bit is accepted"
	);
	memzero(user_mask,sizeof(user_mask));
	user_mask[4]=UINT64_C(1)<<1;
	check(!mm_copy_to_user(mm,base,user_mask,sizeof(user_mask)),
		"seed an unsupported node bit in the high mask word");
	check(
		mempolicy_get_nodes(mm,base,259,&nodes)==EINVAL,
		"a set nodemask bit above NUMA_MAX_NODES is rejected"
	);
	mm_unref(mm);
}

void test_page_refcount(void){
	page*p;
	if(!(p=alloc_page())){
		check(false,"refcount: allocate a page");
		return;
	}
	// a freshly allocated page is owned exactly once
	check(page_ref_read(p)==1,"a new page has one reference");
	check(page_ref_inc(p)==2,"taking a reference counts up");
	check(page_ref_read(p)==2,"the second reference is visible");
	check(page_ref_dec(p)==1,"dropping a reference counts down");
	/*
	 * Direct owners return their allocation to the buddy allocator without a
	 * reference drop. Once it is free, stale users may neither resurrect nor
	 * decrement the frame.
	 */
	free_page(p);
	check(page_ref_read(p)==0,"returning a page clears its reference count");
	check(page_ref_inc(p)==0,"a freed page cannot be resurrected");
	check(page_ref_dec(p)<0,"a freed page cannot be dropped twice");
}

void test_kmem_cache(void){
	kmem_cache*c;
	kmem_cache *small;
	void*a,*b,*keep;
	void *small_obj;
	page *slab_page;
	size_t i;
	void*obj[16];
	bool distinct=true;
	if(!(c=kmem_cache_create("selftest",96,16))){
		check(false,"create a dedicated cache");
		return;
	}
	/*
	 * Hold one object for the whole test. A slab whose last object is
	 * freed goes straight back to the buddy allocator, so without this the
	 * reuse check below would depend on getting the same page back, which
	 * nothing promises.
	 */
	if(!(keep=kmem_cache_alloc(c))){
		check(false,"allocate from a dedicated cache");
		return;
	}
	if(!(a=kmem_cache_alloc(c))){
		check(false,"allocate a second object");
		return;
	}
	check(((uintn_t)a%16)==0,"a cache honours its alignment");
	memset(a,0x77,96);
	kmem_cache_free(c,a);
	// a freed object comes straight back, the freelist is LIFO
	b=kmem_cache_alloc(c);
	check(b==a,"a freed object is reused");
	if(b)kmem_cache_free(c,b);
	// and a batch from one cache must never overlap
	for(i=0;i<ARRAYLEN(obj);i++){
		if(!(obj[i]=kmem_cache_alloc(c))){
			check(false,"fill a dedicated cache");
			return;
		}
		memset(obj[i],(int)i,96);
	}
	for(i=0;i<ARRAYLEN(obj);i++)
		if(*(unsigned char*)obj[i]!=(unsigned char)i)distinct=false;
	check(distinct,"objects from a dedicated cache do not overlap");
	for(i=0;i<ARRAYLEN(obj);i++)kmem_cache_free(c,obj[i]);
	kmem_cache_free(c,keep);
	// a cache rejects a size it can never serve out of one page
	check(kmem_cache_create("toobig",SIZE_64KB,8)==NULL,"an oversized cache is refused");
	check(kmem_cache_create(NULL,32,8)==NULL,"a nameless cache is refused");
	check(kmem_cache_create("zero",0,8)==NULL,"a zero sized cache is refused");
	small = kmem_cache_create("small", 1, 0);
	small_obj = small ? kmem_cache_alloc(small) : NULL;
	slab_page = small_obj ? virt_to_page(small_obj) : NULL;
	check(slab_page && slab_page->objects == PAGE_SLAB_BITMAP_WORDS * 64,
	      "a small cache clamps its object count to bitmap capacity");
	if (small_obj)
		kmem_cache_free(small, small_obj);
	check(!kmem_cache_create("overalign", 16, PAGE_SIZE * 2),
	      "a cache rejects an alignment larger than one slab");
}

void test_large_alloc(void){
	unsigned char*p;
	size_t len=64*PAGE_SIZE,i;
	size_t before=mm_page_free_count();
	bool kept=true;
	/*
	 * Anything past the largest size class bypasses the slab entirely and
	 * comes from the buddy allocator, which is a different free path.
	 */
	if(!(p=mm_mem_alloc(len))){
		check(false,"allocate past the largest size class");
		return;
	}
	check(((uintn_t)p%PAGE_SIZE)==0,"a large allocation is page aligned");
	check(mm_slab_size(p)>=len,"a large allocation reports its real size");
	memset(p,0x9E,len);
	for(i=0;i<len;i+=PAGE_SIZE)if(p[i]!=0x9E)kept=false;
	check(kept,"every page of a large allocation is writable");
	mm_mem_free(p);
	check(mm_page_free_count()==before,"a large allocation is fully returned");
}

void test_memtest(void){
	memtest_report report;
	bool detected;
	void*p;
	// the checker has to notice a corrupted word, or a pass means nothing
	detected=memtest_verify_detection();
	check(detected,"the memory tester detects a bad word");
	if(detected)
		log_debug("the memory tester rejects a corrupted word");
	memzero(&report,sizeof(report));
	// too small to split in half: refused rather than read out of bounds
	check(!memtest_region(NULL,PAGE_SIZE,&report),"a NULL region is refused");
	check(!memtest_region(&report,4,&report),"a region below one word pair is refused");
	// and the real thing over a page of each kind of memory
	memzero(&report,sizeof(report));
	if((p=mm_mem_alloc_pages(1))){
		check(memtest_region(p,PAGE_SIZE,&report),"every pattern passes on a heap page");
		mm_mem_free(p);
	}else check(false,"allocate a page to test");
	check(report.errors==0&&report.tests_failed==0,"the pattern run reported no errors");
	check(report.tests_run>0,"the pattern run counted its tests");
	memzero(&report,sizeof(report));
	check(memtest_pages(PAGE_SIZE,&report),"the buddy allocator holds its patterns");
	memzero(&report,sizeof(report));
	check(memtest_vmalloc(4*PAGE_SIZE,&report),"demand paged memory holds its patterns");
	memzero(&report,sizeof(report));
	check(memtest_slab(&report),"slab objects hold their patterns");
}
