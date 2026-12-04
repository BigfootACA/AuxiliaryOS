/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-font-ex-test"
#include"../../uefi/providers/hii/font-ex-private.h"
#ifdef __aarch64__
#include"../../uefi/execution/arm64/cpu-state-private.h"
#endif
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release(void*data){
	efi_domain_unref(data);
}

static bool temporary_regions(efi_domain*domain,size_t*count){
#ifdef __aarch64__
	efi_arm64_cpu_state*state;
	if(efi_arm64_cpu_begin(domain,&state))return false;
	bool valid=true;
	*count=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l)){
		container_val(region,l,efi_memory_region,node);
		bool table=false;
		/* Firmware identity tables grow with retained conventional capacity.
		 * Only their registered backing survives a successful App unload. */
		for(list*n=list_first(state->chunks);n;n=list_next(n)){
			container_val(chunk,n,efi_arm64_table_chunk,node);
			if(chunk->region!=region)continue;
			table=true;
			valid&=region->type==efi_bs_data&&region->prot==VM_READ&&
				mm_pinned_size(region->memory)==EFI_ARM64_TABLE_CHUNK_PAGES*PAGE_SIZE;
			break;
		}
		if(!table)(*count)++;
	}
	efi_arm64_cpu_end(state);
	return valid;
#else
	*count=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))(*count)++;
	return true;
#endif
}

static void native(unsigned fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native FontEx and resident generator Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish all five typed FontEx methods"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	if(!check(temporary_regions(domain,&regions),"snapshot non-table regions and validate registered firmware table backing"))goto done;
	char*argv[]={fault==2?"/efi/font-ex-image-fault.efi":fault?"/efi/font-ex-fault.efi":"/efi/font-ex-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-font-ex",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load native FontEx fixture with embedded real generator DXE"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native FontEx fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		if(fault)check(!error&&code!=0,"generator fault terminates its entire Runtime without harming the kernel");
		else check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native geometry, colored glyphs, alpha backdrop, stack ABI, notifications, cache/export, ordering and mutation guards pass"
		);
	}
	task_put(pin);
	if(fault){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault unwind reclaims generator raw output, callback arguments, driver pins and every domain mapping"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		size_t remaining=0;
		bool valid=temporary_regions(domain,&remaining);
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
			valid&&regions==remaining&&!domain->provider_calls&&!domain->loaded_images,
			"every success, unsupported, malformed, callback-error and driver-unload path returns temporary regions and Pools"
		);
		efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
		check(state&&!state->bytes,"fixture removes every generated/imported Font list rather than hiding a private glyph cache");
		check(!efi_domain_destroy(domain),"destroy Runtime after all generated glyph work finishes");
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,"normal FontEx teardown reclaims the complete Runtime");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int font_ex_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/font-ex-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native(false);
	native(true);
	native(2);
	log_info("EFI FontEx self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_font_ex,"efi-font-ex","Native FontEx and resident glyph generator lifecycle",
	font_ex_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
