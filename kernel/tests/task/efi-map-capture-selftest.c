/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-map-capture-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../uefi/domain/memory-region.h"

#define CAPTURE_MAP_CAPACITY 4096U

typedef struct capture_fixture{
	efi_domain*domain;
	efi_memory_descriptor*map;
	uintn_t target;
	uint64_t after_mutation;
	unsigned attempts;
	efi_status mutation_status;
	int ram_status;
	bool allocated;
}capture_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int mutate_while_emitting(const efi_memory_descriptor*descriptor,size_t index,void*data){
	capture_fixture*fixture=data;
	if(!index){
		fixture->attempts++;
		uintn_t address=fixture->target;
		fixture->mutation_status=efi_domain_allocate_pages(fixture->domain,allocate_address,efi_rs_data,1,&address);
		if(fixture->mutation_status!=EFI_SUCCESS)return EIO;
		fixture->allocated=true;
		fixture->after_mutation=mm_inventory_version();
		memory_map ram={.base=fixture->target,.size=PAGE_SIZE,.type=MEM_HEAP,.flags={.num=MEM_FLAG_RW}};
		strlcpy(ram.name,"efi-map-capture-emit",sizeof(ram.name));
		fixture->ram_status=mm_add_phy_mem(&ram);
	}
	if(index>=CAPTURE_MAP_CAPACITY)return ENOSPC;
	fixture->map[index]=*descriptor;
	return 0;
}

static const efi_memory_descriptor*covering(const efi_memory_descriptor*map,size_t count,uintn_t address){
	for(size_t i=0;i<count;i++){
		uintn_t first=map[i].physical_start.uintn;
		if(address>=first&&address-first<map[i].pages*PAGE_SIZE)return &map[i];
	}
	return NULL;
}

static void cross_chunk_test(capture_fixture*fixture){
	efi_domain*other=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_memory_region*region=NULL;
	uintn_t allocation=0;
	if(!check(other!=NULL,"create a large ownership span crossing multiple capture chunks"))return;
	bool allocated=efi_domain_allocate_pages(other,allocate_any_pages,efi_rs_data,513,&allocation)==EFI_SUCCESS;
	check(allocated,"allocate513 explicitly typed pages in another Runtime");
	efi_status status=efi_domain_allocate_region(other,efi_loader_data,513*PAGE_SIZE,VM_READ|VM_WRITE,&region);
	check(status==EFI_SUCCESS,"allocate an external pinned region crossing capture chunk boundaries");
	size_t count=CAPTURE_MAP_CAPACITY;
	uintn_t key=0;
	status=efi_domain_get_memory_map(fixture->domain,fixture->map,&count,&key);
	check(status==EFI_SUCCESS,"capture large domains and external regions from another viewer");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		if(allocated){
			const efi_memory_descriptor*first=covering(fixture->map,count,allocation);
			const efi_memory_descriptor*last=covering(fixture->map,count,allocation+512*PAGE_SIZE);
			check(
				first&&last&&first->type==efi_rs_data&&last->type==efi_rs_data&&
				(first->attribute&EFI_MEMORY_RUNTIME)&&(last->attribute&EFI_MEMORY_RUNTIME),
				"typed Runtime allocation overlay retains first and final pages across chunks"
			);
			const efi_memory_descriptor*tail=covering(fixture->map,count,allocation+513*PAGE_SIZE);
			check(tail&&tail->type==efi_reserved_memory_type,"foreign pool tail remains reserved rather than spilling the prior type");
		}
		if(region){
			uintn_t start=mm_pinned_phys(region->memory);
			const efi_memory_descriptor*first=covering(fixture->map,count,start);
			const efi_memory_descriptor*last=covering(fixture->map,count,start+mm_pinned_size(region->memory)-PAGE_SIZE);
			check(
				first&&last&&first->type==efi_loader_data&&last->type==efi_loader_data&&
				(first->attribute&EFI_MEMORY_XP)&&(last->attribute&EFI_MEMORY_XP),
				"external region overlay includes complete backing and permissions across chunks"
			);
		}
	}
	if(region)(void)efi_domain_release_region(other,region);
	if(allocated)(void)efi_domain_free_pages(other,allocation,513);
	(void)efi_domain_destroy(other);
	efi_domain_unref(other);
}

static int efi_map_capture_selftest(void){
	capture_fixture fixture={.mutation_status=EFI_NOT_READY};
	efi_domain_info info;
	uintn_t key=0;
	size_t count=0;
	passed=failed=0;
	fixture.domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	fixture.map=malloc(CAPTURE_MAP_CAPACITY*sizeof(*fixture.map));
	check(fixture.domain&&fixture.map,"create a Runtime and output storage before querying the physical map");
	if(!fixture.domain||!fixture.map)goto done;
	if(efi_domain_query(fixture.domain,&info)){
		check(false,"query the Runtime's real physical allocation pool");
		goto done;
	}
	fixture.target=info.physical_start;
	efi_status status=efi_domain_walk_memory_map(fixture.domain,mutate_while_emitting,&fixture,&count,&key);
	check(status==EFI_SUCCESS,"emitting after capture may allocate memory without invalidating the captured map");
	check(fixture.attempts==1&&fixture.mutation_status==EFI_SUCCESS,"the emit callback executes once and performs a real typed EFI allocation");
	check(key<fixture.after_mutation&&!mm_inventory_snapshot_valid(key),"return the validated capture's MapKey rather than a key from after output mutation");
	check(fixture.ram_status==EBUSY,"RAM preflight refuses an in-use capture buffer without recursive mutex waiting");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		check(entry&&entry->type==efi_conventional_memory,"the immutable captured map retains the allocation target's earlier free state");
	}
	count=CAPTURE_MAP_CAPACITY;
	status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
	check(status==EFI_SUCCESS,"a subsequent query captures the post-output memory state");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		check(entry&&entry->type==efi_rs_data&&(entry->attribute&EFI_MEMORY_RUNTIME),"the next capture includes the real Runtime Services allocation");
		check(key>=fixture.after_mutation,"a later successful capture cannot return the earlier pre-mutation key");
	}
	memory_map existing={0};
	bool found=mm_get_phy_map_item(&existing,MEM_HEAP,0);
	check(found,"find an existing real RAM bank for metadata reservation growth");
	if(found){
		/* Re-register the identical real bank, not an invented physical range. */
		int registered=mm_add_phy_mem(&existing);
		check(!registered,"successful RAM registration reserves capture capacity before committing the real map");
		count=CAPTURE_MAP_CAPACITY;
		status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
		check(status==EFI_SUCCESS,"capture remains available after RAM preflight grows its shared metadata storage");
		if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
			const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
			check(entry&&entry->type==efi_rs_data,"RAM metadata growth preserves existing EFI allocation ownership");
		}
	}
	cross_chunk_test(&fixture);
	uint64_t began=timer_read_milliseconds();
	bool repeated=true;
	for(unsigned i=0;i<16;i++){
		count=CAPTURE_MAP_CAPACITY;
		status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
		if(status!=EFI_SUCCESS||count>CAPTURE_MAP_CAPACITY){
			repeated=false;
			break;
		}
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		if(!entry||entry->type!=efi_rs_data||!(entry->attribute&EFI_MEMORY_RUNTIME))repeated=false;
	}
	check(repeated,"repeated whole-map capture preserves actual allocation ownership and valid descriptors");
	log_info("EFI capture timing:16 queries in %"FMT_U64" ms",timer_read_milliseconds()-began);
done:
	if(fixture.allocated)(void)efi_domain_free_pages(fixture.domain,fixture.target,1);
	free(fixture.map);
	if(fixture.domain){
		(void)efi_domain_destroy(fixture.domain);
		efi_domain_unref(fixture.domain);
	}
	log_info("EFI map capture self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_map_capture,"efi-map-capture","EFI capture before map output",efi_map_capture_selftest,SELFTEST_DEFAULT);
