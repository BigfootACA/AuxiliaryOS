/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-management-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>

static int efi_management_selftest(void){
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/args.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	char*argv[]={
		"/bin/sh","-c",
		"/bin/efi --help >/tmp/efi-help || exit 1; "
		"/bin/efi run --help >/tmp/efi-run-help || exit 2; "
		"/bin/efi create --pages 128 --execution el0 >/tmp/efi-created || exit 3; "
		"cut -d ' ' -f 1 /tmp/efi-created >/tmp/efi-id; read rid </tmp/efi-id; "
		"/bin/efi info $rid || exit 4; "
		"/bin/efi list || exit 5; "
		"/bin/efi run --runtime $rid /efi/HelloWorld.efi || exit 6; "
		"/bin/efi run --runtime $rid /efi/args.efi one 'two words' '\u540d\u79f0' '' || exit 7; "
		"/bin/efi run --runtime $rid /efi/error.efi; [ $? -eq 1 ] || exit 8; "
		"/bin/efi run --runtime $rid /bin/true; [ $? -eq 1 ] || exit 9; "
		"/bin/efi run --runtime $rid /efi/HelloWorld.efi > /tmp/efi-output || exit 10; "
		"grep 'UEFI Hello World!' /tmp/efi-output || exit 11; "
		"cd /efi || exit 12; /bin/efi run --runtime $rid ./HelloWorld.efi || exit 13; cd /; "
		"/bin/efi destroy $rid || exit 14; /bin/efi info $rid; [ $? -eq 1 ] || exit 15; "
		"/bin/efi create --execution el1; [ $? -eq 1 ] || exit 16; "
		"/bin/efi run /efi/HelloWorld.efi || exit 17; "
		"/bin/efi create --pages 64 >/tmp/efi-created || exit 18; "
		"cut -d ' ' -f 1 /tmp/efi-created >/tmp/efi-id; read rid </tmp/efi-id; "
		"/bin/efi run --runtime $rid /efi/hold.efi & held=$!; "
		"sleep 0.1; /bin/efi terminate $rid || exit 19; "
		"wait $held; [ $? -eq 1 ] || exit 20; "
		"/bin/efi info $rid; [ $? -eq 1 ] || exit 21",
		NULL,
	};
	char*envp[]={"PATH=/bin:/sbin","TERM=linux",NULL};
	task*child=user_task_create_args("efi-management",argv[0],argv,envp);
	if(!child)return ENOMEM;
	if(task_start(child)){
		user_task_discard(child);
		return EIO;
	}
	int code=-1;
	if(task_join(child,&code)||code){
		log_error("FAIL: EFI management command matrix exit %d",code);
		return EIO;
	}
	log_info("EFI management self test done: 21 passed, 0 failed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(efi_management,"efi-management","EFI management command self test",efi_management_selftest,SELFTEST_ALLOW_ENODEV);
