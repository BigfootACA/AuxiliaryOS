/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-dxe-test"
#include"../../uefi/providers/dxe/dxe-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static efi_status reject_attributes(void*context,uint64_t base,uint64_t length,uint64_t attributes){
	unsigned*calls=context;
	(void)base;
	(void)length;
	(void)attributes;
	(*calls)++;
	return EFI_ACCESS_DENIED;
}

static void gcd_model(void){
	efi_gcd_map map={0};
	if(!check(efi_gcd_map_create(&map,0x10000,false)==EFI_SUCCESS,"create bounded full-coverage GCD map"))return;
	efi_gcd_range value={.type=efi_gcd_mem_sys_mem,.capabilities=EFI_MEMORY_WB|EFI_MEMORY_XP,.attributes=EFI_MEMORY_WB};
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_SUCCESS&&map.count==3,
		"add splits non-existent descriptors into sorted intervals");
	check(efi_gcd_map_change(&map,0x4000,0x2000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_ACCESS_DENIED&&map.count==3,
		"a multi-descriptor conflict rolls back the whole mutation");
	uint64_t address=0;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_any_search_bottom_up,efi_gcd_mem_sys_mem,12,0x1000,&address,1,2)==EFI_SUCCESS&&
		address==0x1000,"bottom-up aligned allocation tracks both owners");
	address=0;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_any_search_top_down,efi_gcd_mem_sys_mem,12,0x1000,&address,3,0)==EFI_SUCCESS&&
		address==0x4000,"top-down allocation selects highest aligned interval");
	address=0x3fff;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_max_addr_search_bottom_up,efi_gcd_mem_sys_mem,12,0x800,&address,4,0)==EFI_SUCCESS&&
		address==0x2000,"bounded bottom-up allocation treats maximum address inclusively");
	address=0x3fff;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_max_addr_search_top_down,efi_gcd_mem_sys_mem,12,0x1000,&address,5,0)==EFI_SUCCESS&&
		address==0x3000,"bounded top-down allocation honors both maximum and alignment");
	address=0x2801;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_addr,efi_gcd_mem_sys_mem,4,1,&address,6,0)==EFI_NOT_FOUND&&address==0x2801,
		"misaligned exact allocation preserves the caller address");
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_addr,efi_gcd_mem_non_exist,0,1,&address,6,0)==EFI_INVALID_PARAMETER,
		"non-existent space cannot be allocated");
	const efi_gcd_range*range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->image==1&&range->device==2,"descriptor lookup returns real split owner metadata");
	efi_gcd_range empty={0};
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_REMOVE,&empty,NULL,NULL)==EFI_ACCESS_DENIED,
		"removal cannot erase allocated resources");
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_NOT_FOUND,
		"free with an unallocated hole rolls back all earlier intervals");
	range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->image==1,"failed free preserves original ownership");
	unsigned calls=0;
	value.attributes=EFI_MEMORY_WB|EFI_MEMORY_XP;
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_ATTRIBUTES,&value,reject_attributes,&calls)==EFI_ACCESS_DENIED&&calls==1,
		"real attribute backend failure aborts a complete transaction");
	range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->attributes==EFI_MEMORY_WB,"failed backend does not publish false attributes");
	check(efi_gcd_map_change(&map,UINT64_MAX-3,8,EFI_GCD_ADD,&value,NULL,NULL)==EFI_UNSUPPORTED,
		"overflowing physical spans are rejected before allocation");
	check(efi_gcd_map_change(&map,0x1000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x2000,0x800,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x3000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x4000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&map.count==3,
		"all compatible free fragments coalesce without gaps");
	value=(efi_gcd_range){.type=efi_gcd_mem_mmio,.image=7,.firmware=true};
	check(efi_gcd_map_change(&map,0x8000,0x1000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x8000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_ACCESS_DENIED,
		"firmware-owned ranges survive arbitrary client free requests");
	efi_gcd_map_free(&map);
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	uint64_t deadline=timer_read_milliseconds()+3000;
	do{
		(void)efi_domain_query(domain,&info);
		if(info.state==EFI_DOMAIN_DEAD)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	check(info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages&&!domain->regions,
		"DXE teardown frees GCD, core/driver images, callback pins, FV snapshots and pools");
	efi_domain_unref(domain);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"create a fresh real DXE Runtime"))goto done;
	log_info("EFI DXE native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	efi_dxe_state*state=efi_provider_state(domain,EFI_PROVIDER_DXE);
	if(!check(state&&state->backing&&!state->core,"real service table is published before lazy core startup"))goto done;
	char*argv[]={fault?"/efi/dxe-fault.efi":"/efi/dxe-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-dxe-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(!check(child!=NULL,"load native ProcessFirmwareVolume/Dispatch/GCD caller"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native DXE fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		int result=task_join(child,&code);
		if(fault)check(!result&&code!=0,"a patched security callback fault terminates the whole EFI Runtime");
		else check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"actual upstream-packed drivers execute with real PI ordering, trust and ownership");
	}
	task_put(pin);
	if(fault){
		efi_domain_info info={0};
		(void)efi_domain_query(domain,&info);
		check(info.state!=EFI_DOMAIN_LIVE,"callback fault actually aborts the Runtime before test cleanup");
	}else{
		check(!state->dispatching&&state->core&&state->core->state==EFI_IMAGE_RESIDENT&&!state->queue,
			"resident core survives caller exit and completed dispatch releases the activity lock");
		unsigned started=0,waiting=0,failed_count=0;
		for(list*l=list_first(state->drivers);l;l=list_next(l)){
			container_val(driver,l,efi_dxe_driver,node);
			if(driver->state==EFI_DXE_STARTED)started++;
			else if(driver->state==EFI_DXE_WAITING)waiting++;
			else if(driver->state==EFI_DXE_FAILED)failed_count++;
		}
		check(started==10&&waiting==1&&failed_count==1,"private driver states retain PE/TE success, architecture barrier and failed entry");
	}
done:
	destroy_domain(domain);
}

static int dxe_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/dxe-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	gcd_model();
	native(false);
	native(true);
	log_info("EFI DXE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_dxe,"efi-dxe","PI DXE Services, GCD and real driver dependency dispatch",dxe_selftest,SELFTEST_ALLOW_ENODEV);
