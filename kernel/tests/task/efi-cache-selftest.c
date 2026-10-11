/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-cache-test"
#include"../../uefi/execution/execution-private.h"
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

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create isolated Runtime for real cache instructions"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare real EFI services and input/display providers"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-cache-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual cache/JIT instruction fixture"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start cache instruction fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		bool joined=!task_join(child,&code);
		if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"unmapped cache operand faults the Runtime instead of touching host memory");
		else check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"cache synchronization makes real generated/modified instructions execute");
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	if(fault)check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages,"cache operand fault reclaims image, generated code and complete Runtime backing");
	else check(after.state==EFI_DOMAIN_LIVE&&after.free_pages==before.free_pages,"cache/JIT success leaves no hidden Pool or generated-page allocations");
done:
	(void)efi_domain_terminate(domain);
	uint64_t deadline=timer_read_milliseconds()+3000;
	efi_domain_info info={0};
	do{
		(void)efi_domain_query(domain,&info);
		if(info.state==EFI_DOMAIN_DEAD)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"cache fixture Runtime destruction restores every allocation");
	efi_domain_unref(domain);
}

static int cache_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/cache-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native("/efi/cache-probe.efi",false);
	native("/efi/cache-fault.efi",true);
	log_info("EFI cache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_cache,"efi-cache","Native cache instructions, JIT coherence and operand isolation",cache_selftest,SELFTEST_ALLOW_ENODEV);
