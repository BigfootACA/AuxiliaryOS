// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "riscv-mmu-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>

#define TEST_VA SIZE_1GB
#define TEST_PA (8ULL*SIZE_1GB)
#define BLOCK SIZE_2MB

extern void arch_trap_vector(void);

static unsigned int failures;

static void check(bool ok,const char*what){
	if(ok)log_debug("PASS: %s",what);
	else failures++,log_error("FAIL: %s",what);
}

static table_desc*mapping(mmu_table*root,uintn_t address,uint8_t*want){
	uint8_t level=0;
	table_desc*d=mmu_lookup_map_in(root,address,&level);
	if(want)*want=level;
	return d&&d->valid?d:NULL;
}

static bool maps_phys(mmu_table*root,uintn_t address,uint64_t phys){
	table_desc*d=mapping(root,address,NULL);
	return d&&ADDR_FROM_PAGE(d->value>>10)==phys;
}

static bool absent(mmu_table*root,uintn_t address){
	return !mapping(root,address,NULL);
}

static bool block_maps_phys(mmu_table*root,uint64_t phys){
	for(size_t i=0;i<BLOCK/PAGE_SIZE;i++)
		if(!maps_phys(root,TEST_VA+i*PAGE_SIZE,phys+i*PAGE_SIZE))return false;
	return true;
}

static void vma_reservation_test(void){
	mm_struct*mm=mm_new();
	uintn_t image=(uintn_t)image_phy_start;
	size_t image_size=round_up((uintn_t)&kernel_end-(uintn_t)&kernel_start,PAGE_SIZE);
	uintn_t blocked=image+image_size,got=0;
	check(mm!=NULL,"create an address space for reserved-range placement");
	if(!mm)return;
	check(!mm_map_area(mm,blocked,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"place a VMA immediately after the reserved kernel image");
	check(!mm_map_area_unmapped(mm,image+PAGE_SIZE,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0,&got),
		"find a non-fixed range from a hint inside the reserved image");
	check(got!=blocked&&mm_find_area(mm,got)!=NULL,
		"reserved-range skipping retries VMA collision checks");
	mm_unref(mm);
}

static void resident_protnone_walkers_test(void){
	mm_struct*mm=mm_new(),*child=NULL;
	uintn_t base=VIRT_USER_MMAP_BASE+32*PAGE_SIZE,moved;
	uintn_t source_phys=0,moved_phys=0;
	unsigned char vec=0;
	uint32_t value=0x5a17c0de,read=0;
	table_desc*leaf;
	uint8_t level=0;
	check(mm!=NULL,"create an address space for resident PROT_NONE walkers");
	if(!mm)return;
	check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"declare a resident page and a move blocker");
	check(!mm_copy_to_user(mm,base,&value,sizeof(value)),
		"populate the resident PROT_NONE source page");
	check(!mm_protect_area(mm,base,PAGE_SIZE,0),
		"encode a resident page as PROT_NONE");
	spinlock_lock(&mm->lock);
	leaf=mmu_lookup_map_in(mm->root,base,&level);
	if(leaf&&(leaf->valid||table_desc_protnone(leaf))&&level==MMU_LAST_LEVEL)
		source_phys=ADDR_FROM_PAGE(leaf->page);
	spinlock_unlock(&mm->lock);
	check(!mm_mincore_pages(mm,base,PAGE_SIZE,&vec)&&vec==1,
		"mincore reports a resident PROT_NONE page");
	child=mm_clone(mm);
	check(child!=NULL,"clone a resident PROT_NONE page");
	if(child){
		check(!mm_protect_area(child,base,PAGE_SIZE,VM_READ|VM_WRITE)&&
			!mm_copy_from_user(child,&read,base,sizeof(read))&&read==value,
			"clone preserves PROT_NONE data until permissions are restored");
	}
	moved=mm_remap_area(mm,base,PAGE_SIZE,2*PAGE_SIZE,true);
	spinlock_lock(&mm->lock);
	leaf=moved?mmu_lookup_map_in(mm->root,moved,&level):NULL;
	if(leaf&&(leaf->valid||table_desc_protnone(leaf))&&level==MMU_LAST_LEVEL)
		moved_phys=ADDR_FROM_PAGE(leaf->page);
	spinlock_unlock(&mm->lock);
	check(moved&&moved!=base&&moved_phys==source_phys&&
		!mm_mincore_pages(mm,moved,PAGE_SIZE,&vec)&&vec==1,
		"mremap moves a resident PROT_NONE page with its PFN");
	check(moved&&!mm_protect_area(mm,moved,PAGE_SIZE,VM_READ|VM_WRITE),
		"restore permissions on the moved PROT_NONE page before reading");
	check(moved&&!mm_copy_from_user(mm,&read,moved,sizeof(read))&&read==value,
		"mremap preserves data after restoring moved-page permissions");
	if(moved)check(!mm_unmap_area(mm,moved,2*PAGE_SIZE),
		"unmap retires the moved PROT_NONE page and its accounting");
	mm_unref(child);
	mm_unref(mm);
}

static int run(void){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	mmu_table*root=mmu_alloc_tbl();
	table_desc*d;
	uint8_t level=0;

	if(!root)return ENOMEM;
	/* Isolate the walk from the live kernel root copied by mmu_alloc_tbl(). */
	memzero(root->entry,PAGE_SIZE);
	log_debug("=== RISC-V Sv39 mapping self test start ===");
	vma_reservation_test();
	resident_protnone_walkers_test();

	check(mmu_map_virt_to_phy(root,
		round_down((uintn_t)arch_trap_vector,PAGE_SIZE),TEST_PA,
		PAGE_SIZE,MEM_USER,rw)==EACCES,
		"reject a user mapping over the supervisor trap entry");
	{
		memory_map_flags none={0},ro={.num=MEM_FLAG_RO};
		uintn_t va=TEST_VA+4*BLOCK;
		uint64_t pa=TEST_PA+4*BLOCK;
		table_desc*protected;
		check(!mmu_map_virt_to_phy(root,va,pa,PAGE_SIZE,MEM_USER,rw),
			"map a resident user page before PROT_NONE");
		check(!mmu_map_virt_to_phy(root,va,pa,PAGE_SIZE,MEM_USER,none),
			"encode PROT_NONE without discarding the resident PFN");
		protected=mmu_lookup_map_in(root,va,&level);
		check(protected&&table_desc_protnone(protected)&&
			ADDR_FROM_PAGE(protected->page)==pa,
			"PROT_NONE keeps a software resident leaf");
		check(!mmu_map_virt_to_phy(root,va,pa,PAGE_SIZE,MEM_USER,ro),
			"restore read permission after PROT_NONE");
		protected=mmu_lookup_map_in(root,va,&level);
		check(protected&&protected->valid&&protected->read&&!protected->write,
			"restored resident leaf is readable and read only");
	}

	check(mmu_map_virt_to_phy(root,TEST_VA,TEST_PA,BLOCK,MEM_KERNEL,rw)==0,
		"map a 2 MiB kernel leaf");
	d=mapping(root,TEST_VA,&level);
	check(d&&level==2&&ADDR_FROM_PAGE(d->value>>10)==TEST_PA,
		"2 MiB leaf reports block level and physical address");

	check(mmu_unmap_virt(root,TEST_VA,PAGE_SIZE)==0,
		"partially unmap the first page of a 2 MiB leaf");
	check(absent(root,TEST_VA),"first page of split leaf is absent");
	check(maps_phys(root,TEST_VA+PAGE_SIZE,TEST_PA+PAGE_SIZE),
		"page after split keeps its physical address");
	check(maps_phys(root,TEST_VA+BLOCK-PAGE_SIZE,TEST_PA+BLOCK-PAGE_SIZE),
		"last page after split keeps its physical address");
	check(mmu_unmap_virt(root,TEST_VA+PAGE_SIZE,BLOCK-PAGE_SIZE)==0,
		"unmap the remainder of a split leaf");
	check(absent(root,TEST_VA)&&absent(root,TEST_VA+BLOCK-PAGE_SIZE),
		"no pages of the split leaf remain mapped");

	check(mmu_map_virt_to_phy(root,TEST_VA,TEST_PA,BLOCK,MEM_KERNEL,rw)==0&&
		mmu_unmap_virt(root,TEST_VA,BLOCK)==0,
		"unmap an entire 2 MiB leaf");
	check(absent(root,TEST_VA)&&absent(root,TEST_VA+BLOCK-PAGE_SIZE),
		"whole-leaf unmap removes the complete span");

	check(mmu_map_virt_to_phy(root,TEST_VA,TEST_PA,BLOCK,MEM_KERNEL,rw)==0&&
		mmu_unmap_virt(root,TEST_VA+BLOCK/2,PAGE_SIZE)==0,
		"unmap one page in the middle of a 2 MiB leaf");
	check(maps_phys(root,TEST_VA,TEST_PA)&&absent(root,TEST_VA+BLOCK/2)&&
		maps_phys(root,TEST_VA+BLOCK-PAGE_SIZE,TEST_PA+BLOCK-PAGE_SIZE),
		"middle-page unmap preserves both sides of the leaf");

	check(mmu_map_virt_to_phy(root,TEST_VA,TEST_PA,BLOCK,MEM_KERNEL,rw)==0,
		"map a 2 MiB span over a finer page table");
	check(block_maps_phys(root,TEST_PA),
		"block map fills every page of the finer tree");

	check(mmu_unmap_virt(root,TEST_VA+4*BLOCK,BLOCK)==0&&
		block_maps_phys(root,TEST_PA),
		"unmapping an absent span is a no-op");
	check(mmu_map_virt_to_phy(root,TEST_VA+8*BLOCK,
		~(uint64_t)(PAGE_SIZE-1),BLOCK,MEM_KERNEL,rw)==ERANGE,
		"mapping past the physical limit fails");
	check(block_maps_phys(root,TEST_PA),
		"failed map leaves an existing mapping intact");
	check(mmu_unmap_virt(root,TEST_VA+PAGE_SIZE+1,PAGE_SIZE)==EINVAL,
		"unaligned unmap is rejected");
	check(block_maps_phys(root,TEST_PA),
		"rejected unmap leaves an existing mapping intact");

	mmu_free_tbl_rec(root,MMU_ROOT_LEVEL);
	log_info("=== RISC-V Sv39 mapping self test done: %u failed ===",failures);
	return failures?EIO:0;
}

REGISTER_SELFTEST(riscv_mmu,"riscv-sv39","mm_selftest",
	"RISC-V Sv39 mapping self test",run,SELFTEST_DEFAULT);
