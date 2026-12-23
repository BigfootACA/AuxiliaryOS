/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arena-test"
#include"../../uefi/domain/memory-arena.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/notifier.h>

#if defined(__aarch64__)
extern bool efi_nt_errata_test_locate(efi_domain*domain,uint64_t caller,uint64_t*base,uint64_t*size);
extern unsigned efi_nt_errata_patch(efi_execution*image,uint64_t caller);
extern const uint8_t efi_nt_errata_blob[],efi_nt_errata_blob_end[];
#endif

#define ARENA_TEST_PAGES 4099U

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct arena_observer{
	unsigned protects;
	uint32_t populated;
}arena_observer;

static int observe_start(mm_notifier*subscription,const mm_invalidation*range){
	arena_observer*observer=subscription->private;
	if(range->event==MM_INVALIDATE_PROTECT)observer->protects++;
	return 0;
}

static void observe_end(mm_notifier*subscription,const mm_invalidation*range){
	if(range->event!=MM_INVALIDATE_POPULATE)return;
	arena_observer*observer=subscription->private;
	vm_area*area=mm_find_area_locked(subscription->mm,range->start);
	if(area)observer->populated=area->prot;
}

static const mm_notifier_ops arena_observer_ops={.start=observe_start,.end=observe_end};

static void initial_permissions(efi_memory_type type,bool owned){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a fresh arena permission fixture"))return;
	arena_observer execution={0},physical={0};
	mm_notifier first={.ops=&arena_observer_ops,.private=&execution,.start=VIRT_USER_START,.end=VIRT_USER_END};
	mm_notifier second={.ops=&arena_observer_ops,.private=&physical,.start=VIRT_USER_START,.end=VIRT_USER_END};
	if(!check(!mm_notifier_register(domain->mm,&first)&&!mm_notifier_register(domain->physical_mm,&second),
		"observe first publication in both actual Runtime views"))goto done;
	uintn_t address=0;
	uint32_t prot=VM_READ|VM_WRITE|(type==efi_loader_code?VM_EXEC:0);
	efi_status status=owned?efi_domain_allocate_owned(domain,type,ARENA_TEST_PAGES,prot,&address):
		efi_domain_allocate_pages(domain,allocate_any_pages,type,ARENA_TEST_PAGES,&address);
	if(!check(status==EFI_SUCCESS,
		"grow an arena with independently observed publication"))goto done;
	check(execution.populated==prot,"new arena has requested execution rights at first publication");
	check(physical.populated==(owned?prot:VM_READ|VM_WRITE|VM_EXEC),"physical view retains its independent maximum permissions");
	check(!execution.protects&&!physical.protects,"fresh arena allocation needs no permission invalidation after publication");
	uint64_t value=UINT64_MAX;
	check(!mm_copy_from_user(domain->mm,&value,address,sizeof(value))&&!value,
		"the first published page is already scrubbed");
	status=owned?efi_domain_free_owned(domain,address,ARENA_TEST_PAGES):efi_domain_free_pages(domain,address,ARENA_TEST_PAGES);
	check(status==EFI_SUCCESS,"release the observed fresh arena");
done:
	mm_notifier_unregister(&second);
	mm_notifier_unregister(&first);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void large_allocations(efi_domain*domain,efi_domain*foreign){
	efi_domain_info before={0},after={0};
	uintn_t address=0,pool=0,owned=0;
	uint64_t marker=UINT64_C(0x123456789abcdef0),value=0;
	check(!efi_domain_query(domain,&before),"query the initial allocation arena");
	if(!check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,ARENA_TEST_PAGES,&address)==EFI_SUCCESS,
		"allocate a physical identity run larger than the normal buddy ceiling"))return;
	check(!efi_domain_query(domain,&after)&&after.pages>before.pages,"additional arenas are included in capacity accounting");
	check(!mm_copy_to_user(domain->mm,address,&marker,sizeof(marker))&&
		!mm_copy_to_user(domain->mm,address+ARENA_TEST_PAGES*PAGE_SIZE-sizeof(marker),&marker,sizeof(marker)),
		"both ends of a large allocation are writable in the shared Runtime address space");
	check(efi_domain_free_pages(foreign,address,1)==EFI_NOT_FOUND,"another Runtime cannot free a large allocation");
	check(efi_domain_free_pool(domain,address)==EFI_INVALID_PARAMETER,"pool release rejects a large page allocation");
	check(efi_domain_free_pages(domain,address+125*PAGE_SIZE,10)==EFI_SUCCESS,"partial page release crosses record-chunk boundaries");
	check(efi_domain_free_pages(domain,address,ARENA_TEST_PAGES)==EFI_NOT_FOUND,"a free crossing an unallocated hole changes no live page");
	check(!mm_copy_from_user(domain->mm,&value,address,sizeof(value))&&value==marker,"rejected release retains the original data");
	uintn_t hole=address+125*PAGE_SIZE;
	check(efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,10,&hole)==EFI_SUCCESS&&hole==address+125*PAGE_SIZE,
		"exact allocation reuses a hole in the extra arena");
	check(efi_domain_free_pages(domain,address,ARENA_TEST_PAGES)==EFI_SUCCESS,"release a page range made from several allocations");
	check(!efi_domain_query(domain,&after)&&after.pages>before.pages&&after.pages-after.free_pages==before.pages-before.free_pages,
		"last allocation release returns the retained arena to conventional ownership");
	if(check(efi_domain_allocate_pool(domain,efi_bs_data,ARENA_TEST_PAGES*PAGE_SIZE,&pool)==EFI_SUCCESS,"large pool uses chunked source records")){
		size_t extent=0;
		check(efi_domain_pool_extent(domain,pool,&extent)==EFI_SUCCESS&&extent==ARENA_TEST_PAGES*PAGE_SIZE,"large pool extent retains the exact allocation base");
		check(efi_domain_free_pool(domain,pool+PAGE_SIZE)==EFI_INVALID_PARAMETER,"large pool interior pointers cannot release backing");
		check(efi_domain_free_pool(foreign,pool)==EFI_INVALID_PARAMETER,"foreign pool release remains forbidden");
		check(efi_domain_free_pages(domain,pool,1)==EFI_NOT_FOUND,"page release cannot release part of a large pool");
		check(!mm_copy_to_user(domain->mm,pool,&marker,sizeof(marker))&&
			efi_domain_consume_pool(domain,pool,&value,sizeof(value))==EFI_SUCCESS&&value==marker,
			"pool consumption snapshots and releases the correct extra-arena allocation");
	}
	if(check(efi_domain_allocate_owned(domain,efi_loader_code,ARENA_TEST_PAGES,VM_READ|VM_WRITE|VM_EXEC,&owned)==EFI_SUCCESS,
		"kernel-owned firmware objects can grow outside the primary arena")){
		check(efi_domain_free_pages(domain,owned,1)==EFI_NOT_FOUND,"public page release rejects extra-arena object backing");
		check(efi_domain_free_pool(domain,owned)==EFI_INVALID_PARAMETER,"public pool release rejects extra-arena object backing");
		check(efi_domain_protect_owned(domain,owned+128*PAGE_SIZE,1,efi_loader_code,VM_READ|VM_EXEC)==EFI_SUCCESS,
			"owned permission changes address a page in another metadata chunk");
		check(mm_copy_to_user(domain->mm,owned+128*PAGE_SIZE,&marker,sizeof(marker))==EFAULT,"extra-arena protection is applied to the actual mapping");
		check(efi_domain_free_owned(domain,owned,ARENA_TEST_PAGES)==EFI_SUCCESS,"the object owner releases its complete backing");
	}
}

static bool adjacent_arenas_exact(efi_domain*domain,uintn_t*base){
	/* Releasing a buddy interval does not reserve it for the next EFI call:
	 * arena/VMA metadata can legitimately consume its future neighbour.
	 * Retry fixture selection only when the failed target is actually busy. */
	for(unsigned attempt=0;attempt<16;attempt++){
		page*block=alloc_pages(4);
		if(!block)return false;
		/* Leave the lower buddy available for metadata. Claiming the first
		 * four pages instead would make their neighbour the smallest free
		 * buddy, so ordinary record-page allocations preferentially take it. */
		uintn_t first=page_to_phys(block)+4*PAGE_SIZE,second=first+4*PAGE_SIZE;
		free_pages(block,4);
		efi_status status=efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,4,&first);
		if(status!=EFI_SUCCESS){
			if(status==EFI_NOT_FOUND)continue;
			return false;
		}
		status=efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,4,&second);
		if(status==EFI_SUCCESS){
			*base=first;
			return true;
		}
		mm_physical_use uses[4];
		mm_inventory_page_uses(second,uses,ARRAY_SIZE(uses));
		bool busy=false;
		for(size_t i=0;i<ARRAY_SIZE(uses);i++)if(uses[i]!=MM_PHYSICAL_FREE)busy=true;
		(void)efi_domain_free_pages(domain,first,4);
		if(status!=EFI_NOT_FOUND||!busy)return false;
	}
	return false;
}

static bool adjacent_arenas(efi_domain*domain,uintn_t*base){
	/* These are independent exact arenas; the offered-block claim would merge them. */
	efi_arena_block_claim=false;
	bool found=adjacent_arenas_exact(domain,base);
	efi_arena_block_claim=true;
	return found;
}

static void boundary_allocations(efi_domain*domain){
	uintn_t base=0;
	if(!check(adjacent_arenas(domain,&base),"claim adjacent independent physical arenas without reserving future metadata pages"))return;
	check(efi_domain_free_pages(domain,base+2*PAGE_SIZE,4)==EFI_SUCCESS,"FreePages validates ownership over both arena backings");
	uintn_t middle=base+2*PAGE_SIZE;
	check(efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,4,&middle)==EFI_SUCCESS&&middle==base+2*PAGE_SIZE,
		"AllocateAddress stitches adjacent owned free spans");
	check(efi_domain_free_pages(domain,base,8)==EFI_SUCCESS,"a combined release returns both stitched arenas to conventional ownership");
	if(!check(adjacent_arenas(domain,&base),"claim a second adjacent pair for exact-allocation rollback testing"))return;
	check(efi_domain_free_pages(domain,base,4)==EFI_SUCCESS,"release only the prefix arena before rollback testing");
	uintn_t first=base+4*PAGE_SIZE;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	middle=base+2*PAGE_SIZE;
	check(efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,4,&middle)==EFI_NOT_FOUND,
		"a target crossing allocated pages fails after preparing its free prefix");
	uint8_t value;
	check(!efi_domain_query(domain,&after)&&before.pages==after.pages&&before.free_pages==after.free_pages&&
		!mm_copy_from_user(domain->mm,&value,middle,1),"failed exact preparation preserves existing conventional storage and allocation accounting");
	check(efi_domain_free_pages(domain,first,4)==EFI_SUCCESS,"rollback preserves the suffix allocation for its original owner");
}

#if defined(__aarch64__)
static void cross_arena_loader(void){
	efi_domain*domain=efi_domain_create(7,EFI_EXECUTION_EL0);
	uintn_t first=0,second=0;
	bool passed_scan=false;
	if(!check(domain!=NULL,"create a loader scan fixture"))return;
	if(!check(adjacent_arenas(domain,&first),"allocate adjacent loader arenas"))goto done;
	second=first+4*PAGE_SIZE;
	uint32_t dos=UINT32_C(0x5a4d),nt_offset=0x80,signature=UINT32_C(0x4550),image_size=8*PAGE_SIZE;
	check(!mm_copy_to_user(domain->mm,first,&dos,sizeof(dos))&&
		!mm_copy_to_user(domain->mm,first+0x3c,&nt_offset,sizeof(nt_offset))&&
		!mm_copy_to_user(domain->mm,first+0x80,&signature,sizeof(signature))&&
		!mm_copy_to_user(domain->mm,first+0x80+0x50,&image_size,sizeof(image_size))&&
		!mm_copy_to_user(domain->mm,first+0x80+0x04,&(uint32_t){UINT32_C(0xaa64)|(UINT32_C(1)<<16)},sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x80+0x12,&(uint32_t){UINT32_C(0xf0)<<16},sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x188+8,&(uint32_t){0x500},sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x188+12,&(uint32_t){0x1000},sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x188+36,&(uint32_t){UINT32_C(0x20000000)},sizeof(uint32_t)),
		"construct a PE header at the first arena boundary");
	uint64_t base=0,size=0;
	passed_scan=efi_nt_errata_test_locate(domain,first+6*PAGE_SIZE,&base,&size)&&base==first&&size==image_size;
	check(passed_scan,
		"locate a loader whose image spans two Runtime arenas");
	uint64_t function=first+0x1080,slack=first+0x1500;
	uint32_t call=UINT32_C(0x94000000),next=UINT32_C(0xD2800002),patched=0;
	uint32_t actlr_read=UINT32_C(0xD5381027),actlr_write=UINT32_C(0xD5181027);
	check(!mm_copy_to_user(domain->mm,first+0x1010,&actlr_read,sizeof(actlr_read))&&
		!mm_copy_to_user(domain->mm,first+0x1014,&actlr_write,sizeof(actlr_write)),
		"place both ACTLR_EL1 access forms in the cross-arena loader");
	check(!mm_copy_to_user(domain->mm,function,&call,sizeof(call))&&
		!mm_copy_to_user(domain->mm,function+sizeof(call),&next,sizeof(next))&&
		!mm_copy_to_user(domain->mm,first+0x1000,&(uint32_t){UINT32_C(0xfeedface)},sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x107c,&(uint32_t){UINT32_C(0xc001d00d)},sizeof(uint32_t)),
		"place the transfer call in the cross-arena loader");
	efi_execution*image=zalloc(sizeof(*image));
	check(image!=NULL,"allocate a production errata patch fixture");
	if(image)image->domain=domain;
	unsigned actlr=image?efi_nt_errata_patch(image,first+6*PAGE_SIZE):0;
	uint32_t patched_read=0,patched_write=0;
	check(actlr==2&&
		!mm_copy_from_user(domain->mm,&patched_read,first+0x1010,sizeof(patched_read))&&
		!mm_copy_from_user(domain->mm,&patched_write,first+0x1014,sizeof(patched_write))&&
		patched_read==UINT32_C(0xD2800007)&&patched_write==UINT32_C(0xD503201F),
		"errata patch replaces both ACTLR_EL1 forms and reports two successes");
	check(!mm_copy_from_user(domain->mm,&patched,function,sizeof(patched))&&patched!=call,
		"production errata patch redirects a cross-arena loader call");
	uint32_t return_branch=0,head=0,tail=0;
	size_t blob=efi_nt_errata_blob_end-efi_nt_errata_blob;
	uint32_t expected_return=UINT32_C(0x14000000)|((uint32_t)((int64_t)(function-(slack+blob))/4)&UINT32_C(0x3ffffff));
	check(!mm_copy_from_user(domain->mm,&head,slack,sizeof(head))&&
		!mm_copy_from_user(domain->mm,&return_branch,slack+blob,sizeof(return_branch))&&
		!mm_copy_from_user(domain->mm,&tail,first+0x107c,sizeof(tail))&&head!=0&&return_branch==expected_return&&
		tail==UINT32_C(0xc001d00d),"errata blob uses executable section slack and returns to the original transfer");
	uint32_t short_section=0xffc;
	uint8_t zeros[512]={0};
	check(blob+sizeof(uint32_t)<=sizeof(zeros)&&
		!mm_copy_to_user(domain->mm,slack,zeros,blob+sizeof(uint32_t))&&
		!mm_copy_to_user(domain->mm,first+0x188+8,&short_section,sizeof(short_section))&&
		!mm_copy_to_user(domain->mm,function,&call,sizeof(call)),"prepare a loader with insufficient executable slack");
	if(image)image->nt_errata=false;
	actlr=image?efi_nt_errata_patch(image,first+6*PAGE_SIZE):1;
	check(actlr==0&&!mm_copy_from_user(domain->mm,&patched,function,sizeof(patched))&&patched==call,
		"errata patch rejects executable sections without enough slack");
	check(!mm_copy_from_user(domain->mm,&head,first+0x1000,sizeof(head))&&head==UINT32_C(0xfeedface)&&
		!mm_copy_from_user(domain->mm,&tail,first+0x107c,sizeof(tail))&&tail==UINT32_C(0xc001d00d),
		"a rejected loader keeps the code before its transfer function");
	free(image);
	bool rejected=efi_domain_free_pages(domain,first+7*PAGE_SIZE,1)==EFI_SUCCESS&&
		!efi_nt_errata_test_locate(domain,first+6*PAGE_SIZE,&base,&size);
	check(rejected,"reject a loader image with a free page in its span");
	if(passed_scan&&rejected)
		log_info("EFI arena cross-arena loader scan passed");
done:
	if(first)efi_domain_free_pages(domain,first,4);
	if(second)efi_domain_free_pages(domain,second+PAGE_SIZE,2);
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
}
#endif

static void release_domain(void*context){
	efi_domain_unref(context);
}

static void native_probe(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native large-memory Runtime"))return;
	char*argv[]={"/efi/memory-growth-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-memory-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain);
	if(!check(child!=NULL,"load native large-memory Boot Services fixture"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native memory fixture");
		user_task_discard(child);
		task_put(pin);
		goto done;
	}
	int result=-1;
	check(!task_join(child,&result)&&result==0&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native large AllocatePages/Pool, SetMem/CopyMem/CRC and provenance checks pass");
	task_put(pin);
done:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static int arena_selftest(void){
	passed=failed=0;
	initial_permissions(efi_loader_data,false);
	initial_permissions(efi_loader_data,true);
	initial_permissions(efi_loader_code,false);
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0),*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(check(domain&&foreign,"create separate arena lifecycle fixtures")){
		large_allocations(domain,foreign);
		boundary_allocations(domain);
#if defined(__aarch64__)
		cross_arena_loader();
#endif
		uintn_t address=0;
		mm_struct*mm=efi_domain_mm_get(domain);
		check(mm&&efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,ARENA_TEST_PAGES,&address)==EFI_SUCCESS,
			"leave a large allocation live for Runtime destruction");
		check(!efi_domain_destroy(domain),"Runtime destruction revokes every extra arena");
		uint8_t value;
		check(mm&&mm_copy_from_user(mm,&value,address,1)==EFAULT&&
			mm_copy_from_user(mm,&value,address+(ARENA_TEST_PAGES-1)*PAGE_SIZE,1)==EFAULT,
			"surviving mm references cannot read a destroyed Runtime's large backing");
		mm_unref(mm);
	}
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	native_probe();
	log_info("EFI arena self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_arena,"efi-arena","EFI physical allocation growth",arena_selftest,SELFTEST_DEFAULT);
