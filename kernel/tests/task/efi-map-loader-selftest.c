/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * What a boot loader that allocates from the offered free RAM sees afterwards:
 * the rest of the block it started in must stay obtainable, also when the host
 * has already taken a page of it, and the map must not report page permissions
 * (EDK2 clears them) while the real protection stays available elsewhere.
 */
#define TAG "efi-map-loader-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/inventory.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/task-api.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<kernel/tests/selftest.h>
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/memory-arena.h"

#define MAP_CAPACITY 4096U
#define BLOCK (UINT64_C(2)*0x100000)
#define LOADER_STRIDE 48U
/* The type a Windows boot library gives its own allocations. */
#define LOADER_TYPE ((efi_memory_type)0xf0000004U)

static efi_status loader_map_status(efi_execution*image,uintn_t scratch,uintn_t buffer){
	mm_struct*mm=image->domain->mm;
	uintn_t size=MAP_CAPACITY*LOADER_STRIDE;
	uint64_t args[5]={scratch,buffer,scratch+8,scratch+16,scratch+24};
	if(mm_copy_to_user(mm,scratch,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	return efi_service_memory_map(image,args);
}

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static const efi_memory_descriptor*covering(const efi_memory_descriptor*map,size_t count,uintn_t address){
	for(size_t i=0;i<count;i++)
		if(address>=map[i].physical_start.uintn&&address-map[i].physical_start.uintn<map[i].pages*PAGE_SIZE)return &map[i];
	return NULL;
}

/* The whole aligned block `skip` blocks below the highest one the map offers as conventional memory. */
static bool offered_block(const efi_memory_descriptor*map,size_t count,size_t skip,uintn_t*block,uint64_t*attribute){
	for(size_t i=count;i--;){
		uintn_t start=map[i].physical_start.uintn,end=start+map[i].pages*PAGE_SIZE,first=(start+BLOCK-1)&~(uintn_t)(BLOCK-1);
		if(map[i].type!=efi_conventional_memory||first+BLOCK>end)continue;
		for(uintn_t candidate=(end&~(uintn_t)(BLOCK-1))-BLOCK;candidate>=first;candidate-=BLOCK){
			if(!skip--){
				*block=candidate;
				*attribute=map[i].attribute;
				return true;
			}
			if(candidate<BLOCK)break;
		}
	}
	return false;
}

static mm_page_range*host_page(uintn_t address){
	mm_page_range_request request={
		.pages=1,.minimum=address,.maximum=address+PAGE_SIZE-1,.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
	};
	return mm_page_range_alloc(&request);
}

static bool read_map(efi_domain*domain,efi_memory_descriptor*map,size_t*count){
	uintn_t key=0;
	*count=MAP_CAPACITY;
	return check(efi_domain_get_memory_map(domain,map,count,&key)==EFI_SUCCESS,"read the whole-machine map");
}

/* GetMemoryMap as the service a loader calls writes it into the loader's own buffer. */
static bool loader_map(efi_execution*image,uintn_t scratch,uintn_t buffer,efi_memory_descriptor*out,size_t*count){
	mm_struct*mm=image->domain->mm;
	uintn_t size=0,stride=0;
	if(loader_map_status(image,scratch,buffer)!=EFI_SUCCESS)return false;
	if(mm_copy_from_user(mm,&size,scratch,sizeof(size))||mm_copy_from_user(mm,&stride,scratch+16,sizeof(stride)))return false;
	if(stride!=LOADER_STRIDE||size/stride>MAP_CAPACITY)return false;
	for(size_t i=0;i<size/stride;i++)
		if(mm_copy_from_user(mm,&out[i],buffer+i*stride,sizeof(out[i])))return false;
	*count=size/stride;
	return true;
}

/* The host takes every other page; the single pages between are the short runs. */
#define SCATTERED_HOST_PAGES 21U

static struct{
	uintn_t block;
	bool taken[SCATTERED_HOST_PAGES-1];
}short_runs;

static void short_run_hook(enum efi_arena_claim_range_stage stage,uintn_t physical,size_t pages){
	if(stage!=EFI_ARENA_CLAIM_RANGE_TAKEN)return;
	for(unsigned i=0;i<SCATTERED_HOST_PAGES-1;i++){
		uintn_t at=short_runs.block+(2*i+1)*PAGE_SIZE;
		if(at>=physical&&at-physical<pages*PAGE_SIZE)short_runs.taken[i]=true;
	}
}

/*
 * A short run page the kernel allocated first is not the loader's to have, so
 * return the first one the claim took; none it left out may still be free.
 */
static uintn_t claimed_short_run(void){
	uintn_t first=0;
	bool missed=false;
	for(unsigned i=0;i<SCATTERED_HOST_PAGES-1;i++){
		uintn_t at=short_runs.block+(2*i+1)*PAGE_SIZE;
		mm_physical_use use;
		mm_inventory_page_uses(at,&use,1);
		if(short_runs.taken[i]){
			if(!first)first=at;
		}else if(use==MM_PHYSICAL_FREE)missed=true;
	}
	check(!missed,"the claim leaves no free page of the short runs to the host");
	check(first,"the claim keeps pages of the short free runs");
	return first;
}

/* Host pages in front of the request, more free runs than any fixed table holds. */
static void scattered_block(efi_domain*domain,efi_memory_descriptor*map){
	mm_page_range*host[SCATTERED_HOST_PAGES]={0};
	uintn_t block=0,small=0,request=0,high=0;
	uint64_t attribute;
	size_t count,used=0;
	bool allocated=false,low=false,top=false;
	if(!read_map(domain,map,&count)||!offered_block(map,count,1,&block,&attribute)){
		log_info("no second offered block to scatter host pages in");
		return;
	}
	for(unsigned i=0;i<SCATTERED_HOST_PAGES;i++){
		host[i]=host_page(block+2*i*PAGE_SIZE);
		if(host[i])used++;
	}
	if(!check(used==SCATTERED_HOST_PAGES,"the host takes every other page at the start of the block"))goto done;
	request=block+100*PAGE_SIZE;
	high=block+300*PAGE_SIZE;
	memzero(&short_runs,sizeof(short_runs));
	short_runs.block=block;
	efi_arena_claim_range_hook=short_run_hook;
	allocated=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&request)==EFI_SUCCESS;
	efi_arena_claim_range_hook=NULL;
	small=claimed_short_run();
	check(allocated,"an allocation behind host pages in a block with more than sixteen free runs succeeds");
	/* A failed allocation tears down only arenas nobody is using. */
	uintn_t again=request;
	check(allocated&&efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&again)==EFI_NOT_FOUND,
		"allocating the same pages again fails");
	mm_page_range*beside=host_page(high);
	check(!beside,"the host cannot take the rest of that run either");
	if(beside)mm_page_range_unref(beside);
	beside=host_page(small);
	check(!beside,"nor a page of any of the short free runs in front of it");
	if(beside)mm_page_range_unref(beside);
	again=small;
	low=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,1,&again)==EFI_SUCCESS;
	check(low,"a later allocation in the first short run still succeeds");
	again=high;
	top=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&again)==EFI_SUCCESS;
	check(top,"a later allocation in the request's run still succeeds");
	if(top)(void)efi_domain_free_pages(domain,high,4);
	if(low)(void)efi_domain_free_pages(domain,small,1);
	if(allocated)(void)efi_domain_free_pages(domain,request,4);
done:
	for(unsigned i=0;i<SCATTERED_HOST_PAGES;i++)if(host[i])mm_page_range_unref(host[i]);
}

/* The run released by a failed adoption is reused for an object of the test's own. */
static struct{
	mm_pinned_region*probe;
	uintn_t phys;
}adopt_probe;

static bool efi_map_loader_double_return;
REGISTER_CMDLINE(efi_map_loader_double_return) {
	.key = "efi_map_loader_double_return",
	.type = cmd_cb_bool,
	.target.boolean = &efi_map_loader_double_return,
	.val_len = sizeof(efi_map_loader_double_return),
};

static struct{
	uintn_t block;
	uint8_t taken[BLOCK/PAGE_SIZE];
	uint8_t returned[BLOCK/PAGE_SIZE];
	size_t pages;
	bool invalid;
} claim_ranges;

static void claim_range_hook(
	enum efi_arena_claim_range_stage stage, uintn_t physical, size_t pages
)
{
	size_t first;
	uint8_t *count;

	if (physical < claim_ranges.block || physical % PAGE_SIZE ||
		pages > BLOCK / PAGE_SIZE ||
		physical - claim_ranges.block > BLOCK - pages * PAGE_SIZE) {
		claim_ranges.invalid = true;
		return;
	}
	first = (physical - claim_ranges.block) / PAGE_SIZE;
	for (size_t i = 0; i < pages; i++) {
		count = stage == EFI_ARENA_CLAIM_RANGE_TAKEN ?
			&claim_ranges.taken[first + i] :
			&claim_ranges.returned[first + i];
		if (*count == UINT8_MAX ||
			(stage == EFI_ARENA_CLAIM_RANGE_TAKEN && *count) ||
			(stage == EFI_ARENA_CLAIM_RANGE_RETURNED &&
			 !claim_ranges.taken[first + i])) {
			claim_ranges.invalid = true;
			continue;
		}
		(*count)++;
		if (stage == EFI_ARENA_CLAIM_RANGE_TAKEN)
			claim_ranges.pages++;
	}
}

static bool claim_ranges_exact(void)
{
	if (claim_ranges.invalid || !claim_ranges.pages)
		return false;
	for (size_t i = 0; i < BLOCK / PAGE_SIZE; i++)
		if (claim_ranges.taken[i] != (claim_ranges.returned[i] == 1))
			return false;
	return true;
}

static void claim_hook(efi_arena_claim_stage stage){
	if(stage!=EFI_ARENA_CLAIM_ADOPT_FAILED)return;
	adopt_probe.probe=mm_pinned_alloc(0);
	adopt_probe.phys=mm_pinned_phys(adopt_probe.probe);
}

static size_t block_free_pages(uintn_t block){
	mm_physical_use uses[BLOCK/PAGE_SIZE];
	size_t free=0;
	mm_inventory_page_uses(block,uses,BLOCK/PAGE_SIZE);
	for(size_t i=0;i<BLOCK/PAGE_SIZE;i++)if(uses[i]==MM_PHYSICAL_FREE)free++;
	return free;
}

/*
 * A run whose arena cannot be created undoes the whole claim, whichever run it is:
 * the allocation still succeeds from the request alone, and once the Runtime is gone
 * every page is back with the host, none of them leaked.
 */
static void failed_adoption_case(efi_memory_descriptor*map,unsigned fail_at,const char*what){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	enum { HOST_PAGES = 6 };
	mm_page_range*host[HOST_PAGES] = {0};
	static const unsigned int host_page_index[HOST_PAGES] = {0, 2, 4, 200, 300, 400};
	uintn_t block=0,request=0;
	uint64_t attribute;
	size_t count;
	efi_domain_info before = {0}, after = {0};
	bool allocated=false;
	bool ready = false;
	if(!domain||!read_map(domain,map,&count)||!offered_block(map,count,2,&block,&attribute)){
		log_info("no offered block for the failed adoption case");
		goto done;
	}
	for (unsigned int i = 0; i < HOST_PAGES - 1; i++)
		host[i] = host_page(block + host_page_index[i] * PAGE_SIZE);
	if (!check(host[0] && host[1] && host[2] && host[3] && host[4],
		"the host takes pages 0, 2, 4, 200 and 300 of the block"))
		goto done;
	if (!check(!efi_domain_query(domain, &before),
		"snapshot the loader's own bookkeeping before the host allocation"))
		goto done;
	host[HOST_PAGES - 1] = host_page(block + host_page_index[HOST_PAGES - 1] * PAGE_SIZE);
	if (!check(host[HOST_PAGES - 1], "the host allocates a page after the baseline snapshot"))
		goto done;
	ready = true;
	request=block+100*PAGE_SIZE;
	memzero(&claim_ranges, sizeof(claim_ranges));
	claim_ranges.block = block;
	efi_arena_claim_range_hook = claim_range_hook;
	efi_arena_claim_double_return = efi_map_loader_double_return ? 1 : 0;
	adopt_probe.probe=NULL;
	efi_arena_adopt_fail_at=fail_at;
	efi_arena_claim_hook=claim_hook;
	allocated=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&request)==EFI_SUCCESS;
	efi_arena_claim_hook=NULL;
	efi_arena_claim_range_hook = NULL;
	efi_arena_claim_double_return = 0;
	efi_arena_adopt_fail_at=0;
	mm_physical_use use=MM_PHYSICAL_FREE;
	if(adopt_probe.probe)mm_inventory_page_uses(adopt_probe.phys,&use,1);
	check(adopt_probe.probe&&use!=MM_PHYSICAL_FREE,what);
	if(adopt_probe.probe&&use!=MM_PHYSICAL_FREE)mm_pinned_unref(adopt_probe.probe);
	check(allocated,"the allocation succeeds from the request alone");
	check(claim_ranges_exact(),
		"each claimed page returned to the host exactly once");
	bool bookkeeping = !efi_domain_query(domain, &after) &&
		after.pages == before.pages + 4 &&
		efi_domain_info_used_pages(&after) ==
		efi_domain_info_used_pages(&before) + 4;
	check(ready && allocated && bookkeeping,
		"the undone claim left only the request in loader bookkeeping");
	if(allocated)(void)efi_domain_free_pages(domain,request,4);
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		if (ready) {
			efi_domain_info dead = {0};

			check(!efi_domain_query(domain, &dead) &&
				efi_domain_info_used_pages(&dead) == 0,
				"no request arena outlives its Runtime");
		}
		efi_domain_unref(domain);
	}
	for (unsigned int i = 0; i < HOST_PAGES; i++) {
		if (host[i])
			mm_page_range_unref(host[i]);
	}
}

static void failed_adoption(efi_memory_descriptor*map){
	failed_adoption_case(map,1,"a run before the request's failing to adopt leaves nothing released twice");
	failed_adoption_case(map,3,"the request's own run failing to adopt leaves nothing released twice");
	failed_adoption_case(map,4,"a run after the request's failing to adopt leaves nothing released twice");
}

/* Bookkeeping that cannot be had for a claimed run fails the claim cleanly. */
static void failed_bookkeeping(efi_domain*domain,efi_memory_descriptor*map){
	mm_page_range *host = NULL, *after = NULL;
	uintn_t block=0,request=0;
	uint64_t attribute;
	size_t count;
	efi_domain_info before = {0}, current = {0};
	bool allocated=false;
	if(!read_map(domain,map,&count)||!offered_block(map,count,3,&block,&attribute)){
		log_info("no fourth offered block for the bookkeeping failure case");
		return;
	}
	host=host_page(block+2*PAGE_SIZE);
	if(!check(host!=NULL,"the host takes a page of the block"))return;
	if (!check(!efi_domain_query(domain, &before),
		"snapshot the loader's own bookkeeping before the host allocation")) {
		mm_page_range_unref(host);
		return;
	}
	after = host_page(block + 300 * PAGE_SIZE);
	if (!check(after != NULL, "the host allocates a page after the baseline snapshot")) {
		mm_page_range_unref(host);
		return;
	}
	request=block+100*PAGE_SIZE;
	memzero(&claim_ranges, sizeof(claim_ranges));
	claim_ranges.block = block;
	efi_arena_claim_range_hook = claim_range_hook;
	efi_arena_claim_double_return = efi_map_loader_double_return ? 1 : 0;
	efi_arena_claim_faults=1;
	allocated=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&request)==EFI_SUCCESS;
	efi_arena_claim_faults=0;
	efi_arena_claim_range_hook = NULL;
	efi_arena_claim_double_return = 0;
	check(allocated,"the allocation succeeds when a run's bookkeeping cannot be had");
	check(claim_ranges_exact(),
		"each bookkeeping-failed claim returned to the host exactly once");
	check(allocated && !efi_domain_query(domain, &current) &&
		current.pages == before.pages + 4 &&
		efi_domain_info_used_pages(&current) ==
			efi_domain_info_used_pages(&before) + 4,
		"the failed claim left only the request in loader bookkeeping");
	if(allocated)(void)efi_domain_free_pages(domain,request,4);
	if (allocated) {
		efi_domain_info released = {0};

		check(!efi_domain_query(domain, &released) &&
			released.pages == current.pages &&
			efi_domain_info_used_pages(&released) ==
				efi_domain_info_used_pages(&before),
			"FreePages released the request bookkeeping");
	}
	mm_page_range_unref(after);
	mm_page_range_unref(host);
}

/* The host allocator takes every page of the block it can while the loader allocates in it. */
#define STRESS_ROUNDS 8U
static struct{
	uintn_t block;
	mm_page_range*held[BLOCK/PAGE_SIZE];
	size_t count;
	bool go,stop;
}stress;

static int hammer(void*data){
	(void)data;
	while(!__atomic_load_n(&stress.go,__ATOMIC_ACQUIRE))task_yield();
	uint32_t seed=0x2545f491;
	for(unsigned attempt=0;attempt<4*BLOCK/PAGE_SIZE&&!__atomic_load_n(&stress.stop,__ATOMIC_ACQUIRE);attempt++){
		seed=seed*1664525+1013904223;
		size_t page=(seed>>8)%(BLOCK/PAGE_SIZE);
		/* The loader's own pages are the one thing the host may not win. */
		if(page>=16&&page<20)continue;
		mm_page_range*taken=host_page(stress.block+page*PAGE_SIZE);
		if(taken)stress.held[stress.count++]=taken;
	}
	return 0;
}

static void claim_stress(efi_memory_descriptor*map){
	efi_domain*probe=efi_domain_create(6,EFI_EXECUTION_EL0);
	uint64_t attribute;
	size_t count;
	bool found=probe&&read_map(probe,map,&count)&&offered_block(map,count,4,&stress.block,&attribute);
	if(probe){
		(void)efi_domain_destroy(probe);
		efi_domain_unref(probe);
	}
	if(!found){
		log_info("no fifth offered block for the concurrent allocation case");
		return;
	}
	unsigned good=0,clean=0;
	for(unsigned round=0;round<STRESS_ROUNDS;round++){
		efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
		stress.count=0;
		stress.go=stress.stop=false;
		task*child=domain?task_create_kernel_ex("efi-map-hammer",hammer,NULL,TASK_PRIORITY_DEFAULT,false):NULL;
		if(!child||task_start(child)){
			if(child)task_free(child);
			if(domain){
				(void)efi_domain_destroy(domain);
				efi_domain_unref(domain);
			}
			check(false,"start the concurrent host allocator");
			return;
		}
		uintn_t request=stress.block+16*PAGE_SIZE;
		__atomic_store_n(&stress.go,true,__ATOMIC_RELEASE);
		bool allocated=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&request)==EFI_SUCCESS;
		__atomic_store_n(&stress.stop,true,__ATOMIC_RELEASE);
		int result=-1;
		(void)task_join(child,&result);
		if(allocated)good++;
		if(block_free_pages(stress.block)==0)clean++;
		for(size_t i=0;i<stress.count;i++)mm_page_range_unref(stress.held[i]);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	check(good==STRESS_ROUNDS,"the loader's allocation always succeeds while the host allocates around it");
	check(clean==STRESS_ROUNDS,"no page of the block is ever left for the host once the claim is done");
}

static int efi_map_loader_selftest(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_memory_descriptor*map=malloc(MAP_CAPACITY*sizeof(*map));
	mm_page_range*taken=NULL,*beside=NULL;
	uintn_t block=0,address=0,next=0,far=0,code=0,buffer=0,scratch=0;
	efi_execution*image=NULL;
	efi_memory_descriptor*seen=NULL;
	uint64_t attribute=0;
	size_t count;
	bool allocated=false,second=false,third=false,runtime=false,buffered=false;
	passed=failed=0;
	if(!check(domain&&map,"create a Runtime and map storage"))goto done;
	seen=malloc(MAP_CAPACITY*sizeof(*seen));
	image=calloc(1,sizeof(*image));
	if(image)image->domain=domain;
	buffered=image&&seen&&!efi_execution_tables_create(domain)&&
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,MAP_CAPACITY*LOADER_STRIDE/PAGE_SIZE,&buffer)==EFI_SUCCESS&&
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,1,&scratch)==EFI_SUCCESS;
	if(!check(buffered,"allocate the loader's map buffer"))goto done;
	if(!check(read_map(domain,map,&count)&&offered_block(map,count,0,&block,&attribute),
		"the whole-machine map offers an aligned free block"))goto done;
	address=block+16*PAGE_SIZE;
	next=address+4*PAGE_SIZE;
	far=block+BLOCK-8*PAGE_SIZE;
	code=block+300*PAGE_SIZE;
	/* The host took a page of the offered block before the loader's first allocation. */
	taken=host_page(block+100*PAGE_SIZE);
	if(!check(taken!=NULL,"the host takes a page of the offered block first"))goto done;
	allocated=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&address)==EFI_SUCCESS;
	check(allocated,"AllocatePages(AllocateAddress) still succeeds in the partly taken block");
	if(!allocated)goto done;
	check(block_free_pages(block)==0,"no page of the block is left for the host to allocate");
	beside=host_page(next);
	check(!beside,"the host cannot take free pages of the block the loader has started to use");
	uintn_t again=next;
	second=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,4,&again)==EFI_SUCCESS;
	check(second,"the next allocation beside it in the same offered block still succeeds");
	again=far;
	third=efi_domain_allocate_pages(domain,allocate_address,LOADER_TYPE,8,&again)==EFI_SUCCESS;
	check(third,"an allocation beyond the host's page in the same block still succeeds");
	if(read_map(domain,map,&count)){
		const efi_memory_descriptor*entry=covering(map,count,block+60*PAGE_SIZE);
		check(entry&&entry->type==efi_conventional_memory,"untouched pages of the block are still conventional memory");
		entry=covering(map,count,block+100*PAGE_SIZE);
		check(entry&&entry->type!=efi_conventional_memory,"the page the host took is no longer offered");
	}
	bool mapped=buffered&&loader_map(image,scratch,buffer,seen,&count);
	check(mapped,"GetMemoryMap works through the service a loader calls");
	if(mapped){
		const efi_memory_descriptor*entry=covering(seen,count,address);
		check(entry&&entry->type==LOADER_TYPE&&entry->attribute==attribute,
			"a plain allocation shows the attributes the free memory had in the loader's map");
	}
	/* An executable Runtime allocation is a real target for protection changes. */
	uintn_t at=code;
	runtime=efi_domain_allocate_pages(domain,allocate_address,efi_rs_code,4,&at)==EFI_SUCCESS;
	check(runtime,"allocate executable Runtime Services code in the block");
	check(runtime&&efi_domain_update_memory_attributes(domain,code+PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_XP,EFI_MEMORY_ATTRIBUTE_SET)==EFI_SUCCESS,
		"the loader marks one page of it non-executable");
	if(runtime&&read_map(domain,map,&count)){
		const efi_memory_descriptor*entry=covering(map,count,code+PAGE_SIZE);
		check(entry&&(entry->attribute&EFI_MEMORY_XP),"the kernel-side map still carries the protection");
	}
	mapped=runtime&&buffered&&loader_map(image,scratch,buffer,seen,&count);
	check(mapped,"GetMemoryMap still works after the protection change");
	if(mapped){
		bool plain=true;
		for(unsigned i=0;i<4;i++){
			const efi_memory_descriptor*entry=covering(seen,count,code+i*PAGE_SIZE);
			if(!entry||entry->type!=efi_rs_code||entry->attribute!=(attribute|EFI_MEMORY_RUNTIME))plain=false;
		}
		const efi_memory_descriptor*merged=covering(seen,count,code);
		check(plain&&merged&&merged->physical_start.uintn==code&&merged->pages==4,
			"the loader's map reports one RuntimeCode range without page permissions");
		efi_memory_descriptor*snapshot=malloc(256*sizeof(*snapshot));
		size_t used=256;
		uint64_t generation,current=0;
		const efi_memory_descriptor*entry=NULL;
		if(snapshot&&efi_domain_memory_snapshot(domain,snapshot,&used,&generation)==EFI_SUCCESS)entry=covering(snapshot,used,code+PAGE_SIZE);
		check(entry&&(entry->attribute&(EFI_MEMORY_XP|EFI_MEMORY_RUNTIME))==(EFI_MEMORY_XP|EFI_MEMORY_RUNTIME),
			"the Runtime snapshot behind the Memory Attributes Table keeps the protection");
		free(snapshot);
		check(!efi_domain_get_memory_attributes(domain,code+PAGE_SIZE,PAGE_SIZE,&current)&&current==EFI_MEMORY_XP,
			"GetMemoryAttributes reports the protection the loader set");
	}
	efi_domain_state saved_state;
	mutex_lock_uninterruptible(&domain->lock);
	saved_state=domain->state;
	domain->state=EFI_DOMAIN_DYING;
	mutex_unlock(&domain->lock);
	efi_status failed_map=loader_map_status(image,scratch,buffer);
	mutex_lock_uninterruptible(&domain->lock);
	domain->state=saved_state;
	mutex_unlock(&domain->lock);
	check(failed_map==EFI_INVALID_PARAMETER,
		"GetMemoryMap maps internal Runtime snapshot failures to INVALID_PARAMETER");
	scattered_block(domain,map);
	failed_adoption(map);
	failed_bookkeeping(domain,map);
	claim_stress(map);
done:
	if(taken)mm_page_range_unref(taken);
	if(beside)mm_page_range_unref(beside);
	if(runtime)(void)efi_domain_free_pages(domain,code,4);
	if(buffered){
		(void)efi_domain_free_pages(domain,buffer,MAP_CAPACITY*LOADER_STRIDE/PAGE_SIZE);
		(void)efi_domain_free_pages(domain,scratch,1);
	}
	free(image);
	free(seen);
	if(third)(void)efi_domain_free_pages(domain,far,8);
	if(second)(void)efi_domain_free_pages(domain,next,4);
	if(allocated)(void)efi_domain_free_pages(domain,address,4);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	free(map);
	log_info("EFI map loader view self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_map_loader,"efi-map-loader","loader view of free host RAM it allocates from",efi_map_loader_selftest,SELFTEST_DEFAULT);
