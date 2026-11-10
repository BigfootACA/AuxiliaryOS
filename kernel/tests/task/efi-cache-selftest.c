/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-cache-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/arm64/cpu-state.h"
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

static void cache_pin_tests(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_domain*other=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain&&other,"create independent cache operand domains"))goto done;
	if(!check(!efi_arm64_cpu_prepare(domain),"prepare the actual firmware cache translation tables"))goto done;
	uintn_t address=0,foreign=0;
	bool allocated=check(
		efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&address)==EFI_SUCCESS,
		"allocate an owned cache operand"
	);
	bool foreign_allocated=check(
		efi_domain_allocate_owned(other,efi_loader_data,1,VM_READ|VM_WRITE,&foreign)==EFI_SUCCESS,
		"allocate foreign cache operand backing"
	);
	mm_pinned_region*held=NULL,*pin=NULL;
	uintn_t physical=0;
	if(allocated){
		check(
			!efi_arm64_cpu_cache_pin(domain,address+17,VM_READ|VM_WRITE,&held,&physical)&&held&&physical==address+17,
			"cache translation retains the real physical page and interior operand offset"
		);
		check(
			efi_domain_protect_owned(domain,address,1,efi_loader_data,VM_READ)==EFI_SUCCESS,
			"change cache operand protection while its physical backing is retained"
		);
		check(
			efi_arm64_cpu_cache_pin(domain,address,VM_WRITE,&pin,&physical)==EFAULT&&!pin,
			"a retained page cannot bypass current readonly cache operand permission"
		);
		check(
			efi_arm64_cpu_cache_pin(domain,address,VM_EXEC,&pin,&physical)==EFAULT&&!pin,
			"firmware table reads do not grant execute permission to data backing"
		);
		check(
			!efi_arm64_cpu_cache_pin(domain,address,VM_READ,&pin,&physical)&&pin&&physical==address,
			"readonly cache operands remain accessible with the requested read permission"
		);
		mm_pinned_unref(pin);
		pin=NULL;
		check(efi_domain_free_owned(domain,address,1)==EFI_SUCCESS,"return cache storage to conventional ownership with an outstanding pin");
		check(
			!efi_arm64_cpu_cache_pin(domain,address,VM_READ,&pin,&physical)&&pin==held&&physical==address,
			"conventional physical storage keeps its real backing and cache-operand access"
		);
	}
	if(foreign_allocated){
		check(
			efi_arm64_cpu_cache_pin(domain,foreign,VM_READ,&pin,&physical)==EFAULT&&!pin,
			"firmware cache translation rejects another Runtime's physical backing"
		);
		check(efi_domain_free_owned(other,foreign,1)==EFI_SUCCESS,"release foreign cache operand backing");
	}
	mm_pinned_unref(pin);
	mm_pinned_unref(held);
done:
	if(domain)check(!efi_domain_destroy(domain),"destroy the primary cache operand domain");
	if(other)check(!efi_domain_destroy(other),"destroy the foreign cache operand domain");
	efi_domain_unref(domain);
	efi_domain_unref(other);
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
	else check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"cache/JIT success leaves no hidden Pool or generated-page allocations"
	);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"cache fixture Runtime destruction restores every allocation");
	efi_domain_unref(domain);
}

static int cache_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/cache-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	cache_pin_tests();
	native("/efi/cache-probe.efi",false);
	native("/efi/cache-fault.efi",true);
	log_info("EFI cache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_cache,"efi-cache","Native cache instructions, JIT coherence and operand isolation",cache_selftest,SELFTEST_ALLOW_ENODEV);
