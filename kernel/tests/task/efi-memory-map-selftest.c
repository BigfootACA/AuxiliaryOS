/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-map-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>
#include"../../uefi/domain/physical-map-private.h"
#include"../../uefi/domain/domain-private.h"

#define MAP_CAPACITY 4096U
#define EFI_MAP_TEST_BLOCK (UINT64_C(2)*0x100000)

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static const efi_memory_descriptor*covering(const efi_memory_descriptor*map,size_t count,uintn_t address){
	for(size_t i=0;i<count;i++)if(address>=map[i].physical_start.uintn&&address-map[i].physical_start.uintn<map[i].pages*PAGE_SIZE)return &map[i];
	return NULL;
}

static void image_boundaries(void){
	uintn_t base=(uintn_t)image_phy_start,size=(uintn_t)kernel_end-(uintn_t)kernel_start;
	check(efi_kernel_image_intersects(base,size),"the complete image intersects its physical span");
	check(efi_kernel_image_intersects(base,1),"the first byte of the image cannot be skipped");
	check(efi_kernel_image_intersects(base+size-1,1),"the final image byte cannot be skipped");
	check(!efi_kernel_image_intersects(base,0),"an empty interval cannot claim image memory");
	check(!efi_kernel_image_intersects(base+size,PAGE_SIZE),"a range beginning at the image end is disjoint");
	if(base>=PAGE_SIZE){
		check(!efi_kernel_image_intersects(base-PAGE_SIZE,PAGE_SIZE),"a range ending at the first image byte is disjoint");
		check(efi_kernel_image_intersects(base-PAGE_SIZE,PAGE_SIZE+1),"a range crossing the image start retains the image override");
	}
}

static bool read_map(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uintn_t*key){
	*count=MAP_CAPACITY;
	efi_status status=efi_domain_get_memory_map(domain,map,count,key);
	check(status==EFI_SUCCESS,"read a coherent whole-machine EFI physical memory map");
	return status==EFI_SUCCESS;
}

static void check_image(const efi_memory_descriptor*map,size_t count){
	uintn_t base=(uintn_t)image_phy_start,size=(uintn_t)kernel_end-(uintn_t)kernel_start;
	bool complete=true;
	for(uintn_t offset=0;offset<size;offset+=PAGE_SIZE){
		const efi_memory_descriptor*entry=covering(map,count,base+offset);
		if(!entry||!(entry->attribute&EFI_MEMORY_RUNTIME)||(entry->type!=efi_rs_code&&entry->type!=efi_rs_data))complete=false;
	}
	check(complete,"every original kernel image page remains Runtime memory, including alignment gaps");
	const struct{
		const uint8_t*address;
		efi_memory_type type;
		uint64_t attributes;
		const char*description;
	}sections[]={
		{text_start,efi_rs_code,EFI_MEMORY_RO,"kernel .text remains executable read-only RuntimeServicesCode"},
		{setupcode_start,efi_rs_code,EFI_MEMORY_RO,"kernel early executable section remains RuntimeServicesCode"},
		{rodata_start,efi_rs_code,EFI_MEMORY_RO|EFI_MEMORY_XP,"kernel .rodata remains read-only non-executable RuntimeServicesCode"},
		{initdata_start,efi_rs_code,EFI_MEMORY_RO|EFI_MEMORY_XP,"kernel initdata remains read-only non-executable RuntimeServicesCode"},
		{symbols_start,efi_rs_code,EFI_MEMORY_RO|EFI_MEMORY_XP,"kernel symbols remain read-only non-executable RuntimeServicesCode"},
		{data_start,efi_rs_data,EFI_MEMORY_XP,"kernel .data remains writable non-executable RuntimeServicesData"},
		{bss_start,efi_rs_data,EFI_MEMORY_XP,"kernel .bss remains writable non-executable RuntimeServicesData"},
		{mmudata_start,efi_rs_data,EFI_MEMORY_XP,"kernel translation tables remain RuntimeServicesData"},
		{setupdata_start,efi_rs_data,EFI_MEMORY_XP,"kernel early writable state remains RuntimeServicesData"},
		{got_start,efi_rs_data,EFI_MEMORY_XP,"kernel writable GOT remains RuntimeServicesData"},
		{setupstack_start,efi_rs_data,EFI_MEMORY_XP,"kernel setup stack remains RuntimeServicesData"},
		{setupheap_start,efi_rs_code,0,"kernel early WAX arena remains writable executable RuntimeServicesCode"},
	};
	for(size_t i=0;i<ARRAY_SIZE(sections);i++){
		const efi_memory_descriptor*entry=covering(map,count,mm_virt_to_phys((uintn_t)sections[i].address));
		check(
			entry&&entry->type==sections[i].type&&entry->attribute==(EFI_MEMORY_UC|EFI_MEMORY_WC|EFI_MEMORY_WT|EFI_MEMORY_WB|EFI_MEMORY_RUNTIME|sections[i].attributes),
			sections[i].description
		);
	}
}

/* Free host RAM is offered a whole aligned block at a time. */
static bool host_blocks(const efi_memory_descriptor*map,size_t count,const efi_domain_info*info){
	bool offered=false;
	for(size_t i=0;i<count;i++){
		uintn_t start=map[i].physical_start.uintn,end=start+map[i].pages*PAGE_SIZE;
		if(map[i].type!=efi_conventional_memory||(start<info->physical_start+info->pages*PAGE_SIZE&&info->physical_start<end))continue;
		if(start%EFI_MAP_TEST_BLOCK||end%EFI_MAP_TEST_BLOCK)return false;
		offered=true;
	}
	return offered;
}

/* The map must not depend on what the host does with its own pages:
 * loaders retry ExitBootServices only a few times. */
static void host_activity(efi_domain*domain,efi_memory_descriptor*map){
	size_t count=0;
	uintn_t key=0,address=0;
	page*host=alloc_page();
	check(host!=NULL,"allocate a host page");
	if(host&&read_map(domain,map,&count,&key)){
		const efi_memory_descriptor*entry=covering(map,count,page_to_phys(host));
		check(entry&&entry->type==efi_bs_data,"a used host page is BootServicesData");
		free_page(host);
		host=NULL;
		check(efi_domain_map_key_current(domain,key),"freeing a host page keeps the MapKey");
		page*other=alloc_page();
		check(efi_domain_map_key_current(domain,key),"allocating a host page keeps the MapKey");
		uintn_t previous=key;
		if(read_map(domain,map,&count,&key))check(key==previous,"host activity leaves the map and its MapKey unchanged");
		if(other)free_page(other);
		check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,1,&address)==EFI_SUCCESS,
			"allocate from free host RAM");
		check(!efi_domain_map_key_current(domain,key),"a Runtime allocation invalidates the MapKey");
		if(address)(void)efi_domain_free_pages(domain,address,1);
	}
	if(host)free_page(host);
}

/* RAM in more pieces than the table of deferred runs holds still gives a map a loader can take. */
static void scattered_ram(void){
	const size_t many=AXRM_RUNS+2000;
	const uint64_t first=UINT64_C(1)<<40,step=256;
	axrm_run*runs=malloc(many*sizeof(*runs));
	axrm_table*table=calloc(1,sizeof(*table));
	uint64_t lost=0,least=UINT64_MAX;
	bool given=true;
	if(!runs||!table){
		check(false,"allocate the scattered runs");
		goto done;
	}
	for(size_t i=0;i<many;i++)runs[i]=(axrm_run){first+i*step*PAGE_SIZE,1+i*7919%97};
	check(efi_map_compact_runs(runs,AXRM_RUNS,table,&lost)<=512&&!lost,"as many runs as the table holds lose nothing");
	check(efi_map_compact_runs(runs,many,table,&lost)<=512,"more runs than the table holds keep the map short");
	check(table->count==AXRM_RUNS,"the table of deferred runs is full");
	for(size_t i=0;i<table->count;i++){
		size_t at=(table->runs[i].base-first)/(step*PAGE_SIZE);
		given&=at<many&&table->runs[i].base==runs[at].base&&table->runs[i].pages==runs[at].pages;
		least=MIN(least,table->runs[i].pages);
	}
	check(given,"every deferred run is one of the runs of RAM");
	check(lost&&lost<=(many-AXRM_RUNS)*least,"only runs no larger than the ones kept are lost");
done:
	free(runs);
	free(table);
}

static int efi_memory_map_selftest(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0),*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_memory_descriptor*map=malloc(MAP_CAPACITY*sizeof(*map));
	efi_domain_info info={0},other={0};
	mm_struct*user=mm_new();
	uintn_t address=0,foreign_page=0,key=0,previous=0;
	size_t count=0;
	page*kernel=alloc_page();
	passed=failed=0;
	image_boundaries();
	check(domain&&foreign&&map&&user&&kernel,"create physical memory map fixtures");
	if(!domain||!foreign||!map||!user||!kernel)goto done;
	check(!efi_domain_query(domain,&info)&&!efi_domain_query(foreign,&other),"query separate physical reservation pools");
	check(
		efi_domain_get_memory_map(domain,NULL,&count,&key)==EFI_BUFFER_TOO_SMALL&&count>1,
		"a sizing call accounts for the whole machine rather than only the EFI pool"
	);
	if(!read_map(domain,map,&count,&key))goto done;
	bool ordered=true;
	for(size_t i=0;i<count;i++){
		if(!map[i].pages||map[i].physical_start.uintn%PAGE_SIZE||map[i].virtual_start.uintn)ordered=false;
		if(i&&map[i-1].physical_start.uintn+map[i-1].pages*PAGE_SIZE>map[i].physical_start.uintn)ordered=false;
	}
	check(ordered,"physical descriptors are ordered, disjoint and page aligned");
	const efi_memory_descriptor*entry=covering(map,count,info.physical_start);
	check(entry&&entry->type==efi_conventional_memory,"the current Runtime's free reservation is conventional memory");
	uint64_t conventional=0;
	for(size_t i=0;i<count;i++)if(map[i].type==efi_conventional_memory)conventional+=map[i].pages;
	check(conventional>info.pages,"genuine free managed host RAM is available beyond the Runtime's initial pool");
	check(host_blocks(map,count,&info),"free host RAM is offered as whole aligned blocks");
	entry=covering(map,count,other.physical_start);
	check(entry&&entry->type==efi_reserved_memory_type,"another Runtime's free physical pool cannot be allocated by this Runtime");
	entry=covering(map,count,page_to_phys(kernel));
	check(entry&&entry->type==efi_bs_data,"ordinary host kernel allocation is BootServicesData");
	check_image(map,count);
	uintn_t image_page=(uintn_t)image_phy_start;
	check(efi_domain_free_pages(domain,image_page,1)!=EFI_SUCCESS,"FreePages cannot release permanently owned kernel image backing");
	check(efi_domain_free_pool(domain,image_page)!=EFI_SUCCESS,"FreePool cannot release permanently owned kernel image backing");
	uint32_t value=1;
	check(!mm_map_area(user,0x190000,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_write_user(user,0x190000,&value,sizeof(value)),"populate a normal host user executable page");
	uint8_t level=0;
	table_desc*pte=mmu_lookup_map_in(user->root,0x190000,&level);
	uintn_t physical=pte?ADDR_FROM_PAGE(pte->page):0;
	if(read_map(domain,map,&count,&key)){
		entry=covering(map,count,physical);
		check(entry&&entry->type==efi_bs_data,"host user code is BootServicesData");
	}
	check(!mm_protect_area(user,0x190000,PAGE_SIZE,VM_READ|VM_WRITE),"remove user executable permission");
	previous=key;
	if(read_map(domain,map,&count,&key)){
		entry=covering(map,count,physical);
		check(entry&&entry->type==efi_bs_data,"a non-executable host user page is BootServicesData");
		check(key==previous,"host mapping permission changes keep the MapKey");
	}
	check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_code,1,&address)==EFI_SUCCESS,"allocate explicitly typed boot-service code");
	previous=key;
	if(read_map(domain,map,&count,&key)){
		entry=covering(map,count,address);
		check(entry&&entry->type==efi_bs_code,"AllocatePages requested type overrides generic user mapping classification");
		check(key!=previous,"EFI allocation changes invalidate MapKey");
	}
	check(efi_domain_allocate_pages(foreign,allocate_any_pages,efi_rs_data,1,&foreign_page)==EFI_SUCCESS,"allocate another Runtime's persistent service data");
	previous=key;
	if(read_map(domain,map,&count,&key)){
		entry=covering(map,count,foreign_page);
		check(entry&&entry->type==efi_rs_data&&(entry->attribute&EFI_MEMORY_RUNTIME),"include explicit allocations of every Runtime in the whole-machine map");
		check(key!=previous,"other Runtime allocations invalidate the current Runtime's MapKey");
	}
	previous=key;
	check(efi_domain_free_pages(domain,address,1)==EFI_SUCCESS,"release the explicitly allocated page");
	if(read_map(domain,map,&count,&key))check(key!=previous,"page release invalidates the prior MapKey");
	previous=key;
	if(read_map(domain,map,&count,&key))
		check(key==previous&&efi_domain_map_key_current(domain,key),"an unchanged whole-machine query preserves its exact MapKey");
	check(efi_domain_get_memory_map(domain,map,NULL,&key)==EFI_INVALID_PARAMETER,"reject a missing map size output");
	check(efi_domain_get_memory_map(NULL,map,&count,&key)==EFI_INVALID_PARAMETER,"reject a missing EFI Runtime");
	host_activity(domain,map);
	scattered_ram();
done:
	free_page(kernel);
	mm_unref(user);
	free(map);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI memory map self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_memory_map,"efi-map","whole-machine EFI memory map self test",efi_memory_map_selftest,SELFTEST_DEFAULT);
