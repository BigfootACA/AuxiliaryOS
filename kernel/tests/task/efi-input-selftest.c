/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-input-test"
#include"efi-input-selftest/input-test-private.h"

static unsigned passed,failed;

bool efi_input_test_check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_input_test_check(domain!=NULL,"create native physical-input fixture Runtime"))return;
	char*argv[]={"/efi/input-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-input-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(efi_input_test_check(child!=NULL,"load actual native keyboard, mouse and tablet protocol fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			efi_input_test_check(false,"start native physical-input fixture");
			user_task_discard(child);
		}else efi_input_test_check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native QEMU input, event wait and image-owned keyboard callbacks return EFI_SUCCESS"
		);
		task_put(pin);
	}
	efi_input_test_destroy(domain);
}

static int input_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/input-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	efi_input_test_context*context=zalloc(sizeof(*context));
	if(efi_input_test_check(context!=NULL,"allocate input fixtures without retaining stack-backed devices")){
		if(efi_input_test_prepare(context)){
			efi_input_test_keyboard(context);
			efi_input_test_pointer(context);
			efi_input_test_multitouch(context);
			efi_input_test_isolation(context);
			efi_input_test_hotplug(context);
			efi_input_test_layout(context);
		}
		efi_input_test_cleanup(context);
		free(context);
	}
	native_test();
	log_info("EFI input self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_input,"efi-input","EFI physical input protocol and actual event stream self test",
	input_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
