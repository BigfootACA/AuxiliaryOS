/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-el1-large-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<errno.h>

static void release(void*context){
	efi_domain_unref(context);
}

static int efi_el1_large_selftest(void){
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/el1-large-memory.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(!domain)return errno==ENOTSUP?ENODEV:(errno?:ENOMEM);
	char*argv[]={"/efi/el1-large-memory.efi",NULL};
	task*child=user_task_create_format_args("efi-el1-large",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	int result=ENOMEM;
	if(child){
		task*pin=task_get(child);
		result=task_start(child);
		if(result)user_task_discard(child);
		else{
			int code=-1;
			result=task_join_handoff(child,&code);
			if(!result&&(code||!pin->image_status_valid||pin->image_status!=EFI_SUCCESS))result=EIO;
			if(result)log_error("FAIL: large EL1 LoaderCode image exited %d, exec error %d",code,pin->exec_error);
		}
		task_put(pin);
	}
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	log_info("EFI EL1 large memory self test done: %u passed, %u failed",result?0U:1U,result?1U:0U);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_el1_large,"efi-el1-large","actual large EFI EL1 memory activation",efi_el1_large_selftest,SELFTEST_ALLOW_ENODEV);
