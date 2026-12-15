/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/swap.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static uintn_t mapping_phys(mm_struct*mm,uintn_t address){
	uint8_t level=0;
	table_desc*descriptor=mmu_lookup_map_in(mm->root,address,&level);
	return descriptor&&descriptor->valid&&level==MMU_LAST_LEVEL?ADDR_FROM_PAGE(descriptor->page):UINTN_MAX;
}

static void instruction_copy_tests(mm_struct*mm,mm_pinned_region*region,uintn_t base,uint32_t value){
	uintn_t alias=base+64*PAGE_SIZE;
	uint32_t copied=UINT32_MAX;
	check(
		mm_copy_from_executable(mm,&copied,base,sizeof(copied))==EFAULT&&copied==UINT32_MAX,
		"readable data cannot become an instruction fetch without execute permission"
	);
	check(
		!mm_map_pinned(mm,alias,region,0,PAGE_SIZE,VM_READ|VM_EXEC)&&
		!mm_copy_from_executable(mm,&copied,alias,sizeof(copied))&&copied==value,
		"read the actual pinned RX alias rather than treating its virtual address as physical"
	);
	check(!mm_protect_area(mm,alias,PAGE_SIZE,VM_READ),"revoke execute permission on the actual instruction view");
	copied=UINT32_MAX;
	check(
		mm_copy_from_executable(mm,&copied,alias,sizeof(copied))==EFAULT&&copied==UINT32_MAX&&
		!mm_copy_from_user(mm,&copied,alias,sizeof(copied))&&copied==value,
		"instruction reads reject NX while ordinary readable copies remain valid"
	);
	check(!mm_protect_area(mm,alias,PAGE_SIZE,VM_READ|VM_EXEC),"restore execute permission without granting write access");
	check(!mm_copy_from_executable(mm,&copied,alias,sizeof(copied))&&copied==value,"readonly RX mappings remain valid instruction sources");
	check(!mm_unmap_pinned(mm,alias,PAGE_SIZE),"revoke the mapped RX alias");
	check(mm_copy_from_executable(mm,&copied,alias,sizeof(copied))==EFAULT,"instruction copies reject a revoked alias while backing stays pinned");
	check(
		mm_copy_from_executable(mm,&copied,UINTN_MAX,sizeof(copied))==EFAULT&&
		mm_copy_from_executable(NULL,&copied,base,sizeof(copied))==EINVAL&&
		mm_copy_from_executable(mm,NULL,base,sizeof(copied))==EINVAL,
		"instruction reads retain user bounds and invalid-argument checks"
	);
}

static void lookup_lifetime_tests(void){
	mm_struct*mm=mm_new(),*child=NULL;
	uintn_t base=VIRT_USER_MMAP_BASE,other=base+8*PAGE_SIZE;
	uint32_t value=37,copied=0;
	check(mm!=NULL,"create a separate address space for lookup lifetime checks");
	if(!mm)return;
	bool mapped=!mm_map_area(mm,base,4*PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(mm,other,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0);
	check(mapped,"create separate executable and writable lookup ranges");
	if(!mapped)goto done;
	check(
		!mm_copy_to_user(mm,base+PAGE_SIZE,&value,sizeof(value))&&
		!mm_copy_to_user(mm,base+2*PAGE_SIZE,&value,sizeof(value))&&
		!mm_copy_to_user(mm,other,&value,sizeof(value)),"populate the real backing behind alternating lookup ranges"
	);
	bool consistent=true;
	spinlock_lock(&mm->lock);
	vm_area*first=mm_find_area_locked(mm,base),*second=mm_find_area_locked(mm,other);
	for(unsigned i=0;i<64;i++){
		consistent&=first&&second&&first!=second&&mm_find_area_locked(mm,base+3*PAGE_SIZE)==first&&
			mm_find_area_locked(mm,other+PAGE_SIZE-1)==second;
	}
	consistent&=!mm_find_area_locked(mm,base-1)&&!mm_find_area_locked(mm,base+4*PAGE_SIZE)&&!mm_find_area_locked(mm,other+PAGE_SIZE);
	spinlock_unlock(&mm->lock);
	check(consistent,"alternating lookups retain live range identity and exclusive bounds");
	check(mm_find_area_locked(NULL,base)==NULL,"locked lookup rejects a missing address space");
	check(!mm_protect_area(mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ),"split a warm lookup range and reduce its permissions");
	check(
		mm_copy_to_user(mm,base+PAGE_SIZE,&value,sizeof(value))==EFAULT&&
		mm_copy_from_executable(mm,&copied,base+PAGE_SIZE,sizeof(copied))==EFAULT&&
		!mm_copy_from_user(mm,&copied,base+PAGE_SIZE,sizeof(copied))&&copied==value,
		"warm lookup pointers cannot retain old write or execute permissions after a split"
	);
	check(!mm_copy_from_user(mm,&copied,base+2*PAGE_SIZE,sizeof(copied))&&copied==value,"warm the tail that will be trimmed");
	check(!mm_unmap_area(mm,base+2*PAGE_SIZE,PAGE_SIZE),"remove a page from a cached range");
	check(
		mm_copy_from_user(mm,&copied,base+2*PAGE_SIZE,sizeof(copied))==EFAULT,
		"changed cached bounds do not authorize an unmapped hole"
	);
	check(!mm_unmap_area(mm,base,4*PAGE_SIZE),"release every split VMA behind a warm lookup");
	check(
		mm_copy_from_user(mm,&copied,base,sizeof(copied))==EFAULT&&
		!mm_copy_from_user(mm,&copied,other,sizeof(copied))&&copied==value,
		"released lookup objects disappear while another live range remains accessible"
	);
	bool recycled=true;
	for(unsigned i=0;i<32;i++){
		value=i+1;
		recycled&=!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
			!mm_copy_to_user(mm,base,&value,sizeof(value))&&
			!mm_copy_from_user(mm,&copied,base,sizeof(copied))&&copied==value&&
			mm_copy_from_executable(mm,&copied,base,sizeof(copied))==EFAULT;
		recycled&=!mm_unmap_area(mm,base,PAGE_SIZE)&&mm_copy_from_user(mm,&copied,base,sizeof(copied))==EFAULT;
		recycled&=!mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE|VM_ANON,NULL,0)&&
			mm_copy_to_user(mm,base,&value,sizeof(value))==EFAULT&&
			!mm_copy_from_user(mm,&copied,base,sizeof(copied))&&!copied&&!mm_unmap_area(mm,base,PAGE_SIZE);
	}
	check(recycled,"allocator reuse and replacement VMAs never revive cached backing or permissions");
	value=83;
	check(
		!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_copy_to_user(mm,base,&value,sizeof(value)),"create a warm mapping with its growth path blocked"
	);
	uintn_t moved=mm_remap_area(mm,base,PAGE_SIZE,2*PAGE_SIZE,true);
	check(
		moved&&moved!=base&&mm_copy_from_user(mm,&copied,base,sizeof(copied))==EFAULT&&
		!mm_copy_from_user(mm,&copied,moved,sizeof(copied))&&copied==value,
		"moving a mapping retires its old lookup and preserves actual page contents"
	);
	child=mm_clone(mm);
	check(child!=NULL,"clone a populated address space without inheriting lookup object pointers");
	if(child&&moved){
		check(!mm_copy_from_user(child,&copied,moved,sizeof(copied))&&copied==value,"cloned lookup finds the child's actual mapping");
		check(
			!mm_unmap_area(child,moved,2*PAGE_SIZE)&&mm_copy_from_user(child,&copied,moved,sizeof(copied))==EFAULT&&
			!mm_copy_from_user(mm,&copied,moved,sizeof(copied))&&copied==value,
			"retiring a child's warm lookup leaves the parent's independent mapping intact"
		);
	}
done:
	mm_unref(child);
	mm_unref(mm);
}

static void resident_protnone_pin_test(void){
	mm_pinned_region*region=mm_pinned_alloc(1);
	mm_struct*mm=mm_new();
	uintn_t base=VIRT_USER_MMAP_BASE+96*PAGE_SIZE;
	bool ok=region&&mm;
	check(ok,"create a pinned PROT_NONE lifecycle fixture");
	if(!ok)goto done;
	check(!mm_map_pinned(mm,base,region,0,PAGE_SIZE,VM_READ|VM_WRITE),
		"map a pinned page for the PROT_NONE lifecycle");
	check(!mm_protect_pinned(mm,base,PAGE_SIZE,0),
		"protect a pinned resident page with PROT_NONE");
	check(!mm_unmap_pinned(mm,base,PAGE_SIZE)&&!mm->mapped_pages,
		"unmap recognizes and releases a pinned PROT_NONE leaf");
done:
	mm_unref(mm);
	mm_pinned_unref(region);
}

static void scattered_tests(void){
	mm_pinned_region*region=mm_pinned_alloc_scattered(4);
	mm_struct*mm=mm_new(),*child=NULL;
	uintn_t base=VIRT_USER_MMAP_BASE+32*PAGE_SIZE;
	uint32_t value,copied=0;
	bool good=region&&mm;
	check(good,"create scattered pinned backing and an address space");
	if(!good)goto done;
	check(mm_pinned_size(region)==4*PAGE_SIZE&&!mm_pinned_phys(region)&&mm_pinned_data(region),
		"scattered backing has a full page set and a kernel alias");
	good=!mm_map_pinned(mm,base,region,0,4*PAGE_SIZE,VM_READ|VM_WRITE);
	check(good,"map every scattered page into user space");
	for(unsigned i=0;good&&i<4;i++){
		value=0x51000000U+i;
		memcpy((uint8_t*)mm_pinned_data(region)+i*PAGE_SIZE,&value,sizeof(value));
		good=mapping_phys(mm,base+i*PAGE_SIZE)==mm_pinned_phys_at(region,i*PAGE_SIZE)&&
			!mm_copy_from_user(mm,&copied,base+i*PAGE_SIZE,sizeof(copied))&&copied==value;
	}
	check(good,"each user page resolves to its own pinned physical page");
	child=mm_clone(mm);
	check(child&&mapping_phys(child,base+3*PAGE_SIZE)==mm_pinned_phys_at(region,3*PAGE_SIZE),
		"a cloned address space preserves scattered page mappings");
	done:
	mm_unref(child);
	mm_unref(mm);
	mm_pinned_unref(region);
}

static bool slice_rejected(mm_pinned_region*region,size_t offset,size_t size){
	mm_pinned_region*slice;
	errno=0;
	slice=mm_pinned_slice(region,offset,size);
	if(slice)mm_pinned_unref(slice);
	return !slice&&errno==EINVAL;
}

static void slice_tests(void){
	mm_pinned_region*parent=mm_pinned_alloc(2),*slice=NULL;
	mm_struct*mm=NULL;
	uintn_t base=0,address=0;
	uint8_t*data;
	uint32_t value=0x51c3a701,readback=0;
	check(parent!=NULL,"allocate a parent pinned region for slice tests");
	if(!parent)return;
	base=mm_pinned_phys(parent);
	data=mm_pinned_data(parent);
	slice=mm_pinned_slice(parent,PAGE_SIZE,2*PAGE_SIZE);
	check(
		slice&&mm_pinned_phys(slice)==base+PAGE_SIZE&&
		mm_pinned_phys_at(slice,0)==base+PAGE_SIZE&&
		mm_pinned_phys_at(slice,2*PAGE_SIZE-1)==base+3*PAGE_SIZE-1&&
		mm_pinned_data(slice)==data+PAGE_SIZE&&
		mm_pinned_size(slice)==2*PAGE_SIZE,
		"a pinned slice exposes its aligned subrange physical, kernel and size views"
	);
	check(
		slice_rejected(NULL,0,PAGE_SIZE)&&
		slice_rejected(parent,0,0)&&
		slice_rejected(parent,1,PAGE_SIZE)&&
		slice_rejected(parent,PAGE_SIZE,PAGE_SIZE+1)&&
		slice_rejected(parent,4*PAGE_SIZE,PAGE_SIZE)&&
		slice_rejected(parent,PAGE_SIZE,4*PAGE_SIZE),
		"pinned slices reject null, zero, unaligned and out-of-range requests"
	);
	if(slice){
		memcpy(mm_pinned_data(slice),&value,sizeof(value));
		memcpy(&readback,data+PAGE_SIZE,sizeof(readback));
		check(readback==value,"a pinned slice aliases its parent backing");
		mm_pinned_unref(parent);
		parent=NULL;
		check(
			mm_pinned_phys(slice)==base+PAGE_SIZE&&
			mm_pinned_data(slice)==data+PAGE_SIZE,
			"a pinned slice keeps its parent backing alive after the parent reference drops"
		);
		mm=mm_new();
		address=VIRT_USER_MMAP_BASE+64*PAGE_SIZE;
		check(
			mm&&!mm_map_pinned(mm,address,slice,0,2*PAGE_SIZE,VM_READ|VM_WRITE),
			"map a pinned slice into user space"
		);
		if(mm){
			readback=0;
			check(
				mapping_phys(mm,address)==base+PAGE_SIZE&&
				mapping_phys(mm,address+PAGE_SIZE)==base+2*PAGE_SIZE&&
				!mm_copy_from_user(mm,&readback,address,sizeof(readback))&&
				readback==0x51c3a701,
				"a mapped slice reads and translates to its parent pages"
			);
			value=0x6b2d9c11;
			check(
				!mm_copy_to_user(mm,address+PAGE_SIZE+sizeof(uint32_t),&value,sizeof(value))&&
				!memcmp(mm_pinned_data(slice)+PAGE_SIZE+sizeof(uint32_t),&value,sizeof(value)),
				"writes through a mapped slice reach the parent backing"
			);
			check(!mm_unmap_pinned(mm,address,2*PAGE_SIZE),"release the mapped slice view");
		}
	}
	mm_unref(mm);
	mm_pinned_unref(slice);
	mm_pinned_unref(parent);
}

static int pinned_selftest(void){
	mm_pinned_region*region=mm_pinned_alloc(2);
	mm_struct*mm=mm_new(),*child=NULL;
	uintn_t base;
	uint32_t value=0x54321098,readback=0;
	passed=failed=0;
	lookup_lifetime_tests();
	scattered_tests();
	resident_protnone_pin_test();
	slice_tests();
	check(region&&mm,"create pinned physical backing and an address space");
	if(!region||!mm)goto done;
	base=mm_pinned_phys(region);
	check(mm_pinned_size(region)==4*PAGE_SIZE,"reserve the requested contiguous physical pages");
	check(mm_map_pinned(mm,base,region,0,4*PAGE_SIZE,VM_READ|VM_WRITE)==0,"install a physical identity mapping");
	check(mapping_phys(mm,base)==base&&mapping_phys(mm,base+3*PAGE_SIZE)==base+3*PAGE_SIZE,"page tables preserve the real physical addresses");
	check(mm_copy_to_user(mm,base,&value,sizeof(value))==0,"write through the pinned user mapping");
	memcpy(&readback,mm_pinned_data(region),sizeof(readback));
	check(readback==value,"the user mapping aliases the owned backing directly");
	check(mm_map_pinned(mm,base,region,0,PAGE_SIZE,VM_READ)==EEXIST,"reject overlaps without replacing the existing mapping");
	check(mm_copy_to_user(mm,base,&value,sizeof(value))==0,"an overlap failure preserves existing write permissions");
	check(!mm_protect_pinned(mm,base+PAGE_SIZE,2*PAGE_SIZE,VM_READ),"atomically protect a middle pinned span with two boundary splits");
	check(mm_copy_to_user(mm,base+PAGE_SIZE,&value,sizeof(value))==EFAULT&&
		!mm_copy_to_user(mm,base,&value,sizeof(value))&&!mm_copy_to_user(mm,base+3*PAGE_SIZE,&value,sizeof(value)),
		"pinned permission changes leave both outside boundaries writable");
	check(mm_protect_pinned(mm,base,5*PAGE_SIZE,VM_READ|VM_WRITE)==ENOENT&&
		mm_copy_to_user(mm,base+PAGE_SIZE,&value,sizeof(value))==EFAULT,"a protection range crossing a hole preserves old permissions");
	check(!mm_protect_pinned(mm,base+PAGE_SIZE,2*PAGE_SIZE,VM_READ|VM_WRITE),"restore middle pinned permissions without changing physical backing");
	check(mm->areas&&!list_next(list_first(mm->areas)),"restoring pinned permissions coalesces the original contiguous view");
	instruction_copy_tests(mm,region,base,value);
	check(mm_map_pinned(mm,base+8*PAGE_SIZE,region,4*PAGE_SIZE,PAGE_SIZE,VM_READ)==EINVAL,"reject ranges outside the physical object");
	check(mm_remap_area(mm,base,4*PAGE_SIZE,8*PAGE_SIZE,true)==0,"mremap cannot move pinned physical backing");
	check(mm_migrate_user_page(mm,base)!=0&&mapping_phys(mm,base)==base,"compaction cannot replace pinned backing");
	check(mm_reclaim_address_space(mm,4,MM_RECLAIM_FILE|MM_RECLAIM_SWAP)==0,"direct reclaim cannot drop pinned backing");
	child=mm_clone(mm);
	check(child!=NULL,"clone an address space containing pinned mappings");
	if(child){
		value=0xABCDEF01;
		check(mapping_phys(child,base)==base,"the child retains the original physical mapping");
		check(mm_copy_to_user(child,base,&value,sizeof(value))==0,"the child writes shared physical backing");
		check(mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&readback==value,"cloning does not introduce COW into pinned backing");
		check(mm_protect_area(child,base+PAGE_SIZE,PAGE_SIZE,VM_READ)==0,"split a pinned VMA to change page permissions");
		check(mm_copy_to_user(child,base+PAGE_SIZE,&value,sizeof(value))==EFAULT,"split mappings enforce their new permissions");
	}
	check(mm_unmap_pinned(mm,base+PAGE_SIZE,PAGE_SIZE)==0,"release a middle range with a prepared VMA split");
	check(mm_copy_from_user(mm,&readback,base+PAGE_SIZE,sizeof(readback))==EFAULT,"a released pinned range is inaccessible");
	check(mm_unmap_pinned(mm,base,4*PAGE_SIZE)==ENOENT,"reject a release spanning an unallocated hole");
	check(mapping_phys(mm,base)==base&&mapping_phys(mm,base+2*PAGE_SIZE)==base+2*PAGE_SIZE,"a failed release preserves every remaining mapping");
	mm_pinned_unref(region);
	region=NULL;
	mm_unref(mm);
	mm=NULL;
	if(child){
		check(mm_copy_from_user(child,&readback,base,sizeof(readback))==0&&readback==value,"surviving VMAs retain backing after its creator and parent release it");
	}
done:
	mm_unref(child);
	mm_unref(mm);
	mm_pinned_unref(region);
	log_info("pinned memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pinned,"pinned","pinned physical memory self test",pinned_selftest,SELFTEST_DEFAULT);
