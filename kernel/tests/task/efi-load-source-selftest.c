/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-load-source-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/memory-region.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void context_release(void*data){
	efi_domain_unref(data);
}

static void execute(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create independent protocol image-loading Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"create real service tables and provider protocols"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	list*original_regions=domain->regions;
	size_t original_count=0,original_bytes=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l)){
		container_val(region,l,efi_memory_region,node);
		original_count++;
		original_bytes+=mm_pinned_size(region->memory);
	}
	char*argv[]={fault?"/efi/load-source-fault.efi":"/efi/load-source-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-load-source-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	if(!check(child!=NULL,"load actual native SFS/LoadFile/LoadFile2 fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start protocol image-loading fixture");
		user_task_discard(child);
	}else{
		int r=task_join(child,&code);
		if(fault)check(!r&&code!=0,"guest LoadFile fault kills its EFI execution without killing the host");
		else check(!r&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native protocol sources, boot policy, fifth argument, partial reads and cleanup pass");
	}
	task_put(pin);
	uint64_t deadline=timer_read_milliseconds()+3000;
	if(fault){
		do{
			(void)efi_domain_query(domain,&after);
			if(after.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(timer_read_milliseconds()<deadline);
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
			"fault unwind reclaims all source buffers, path, stack, images and interface parameters");
	}else{
		(void)efi_domain_query(domain,&after);
		size_t count=0,bytes=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l)){
			container_val(region,l,efi_memory_region,node);
			count++;
			bytes+=mm_pinned_size(region->memory);
		}
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&domain->regions==original_regions&&
			count==original_count&&bytes==original_bytes,
			"successful and rejected protocol loads return exactly their private temporary allocations");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int load_source_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/load-source-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	execute(false);
	execute(true);
	log_info("EFI load source self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_load_source,"efi-load-source","Native protocol-backed image loading",load_source_selftest,SELFTEST_ALLOW_ENODEV);
