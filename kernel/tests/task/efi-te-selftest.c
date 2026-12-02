/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-te-test"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>

static unsigned passed,failed;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static void release(void*context){
	efi_domain_unref(context);
}

static void execute(efi_domain*domain,char*path){
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	char*argv[]={path,NULL};
	task*child=user_task_create_format_args("efi-te",path,argv,NULL,NULL,efi_domain_ref(domain),release);
	if(!check(child!=NULL,"ordinary exec probing recognizes actual TE and PE caller files"))return;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start actual upstream TE regression");
		user_task_discard(child);
	}else{
		int code=-1;
		check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"real TE entry executes data relocations, BSS, page-relative references and Boot Services");
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	check(after.state==EFI_DOMAIN_LIVE&&before.free_pages==after.free_pages,
		"returning TE application releases its complete biased allocation and image metadata");
}

static int efi_te_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/te-native.te",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare a real Runtime for native TE execution"))goto done;
	log_debug("EFI TE native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	execute(domain,"/efi/te-native.te");
	execute(domain,"/efi/te-parent.efi");
done:
	if(domain){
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
		check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages&&!domain->regions,"TE Runtime teardown releases every physical page");
		efi_domain_unref(domain);
	}
	log_info("EFI TE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_te,"efi-te","actual upstream TE executable probing and LoadImage",efi_te_selftest,SELFTEST_ALLOW_ENODEV);
