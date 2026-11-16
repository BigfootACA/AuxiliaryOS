/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-loadfile2-initrd-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

static int loadfile2_initrd_selftest(void){
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/loadfile2-initrd-probe.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	if(file_open(NULL,&fixture,"/efi/loadfile2-initrd-absent.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	if(file_open(NULL,&fixture,"/efi/loadfile2-nested.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	char*argv[]={
		"/bin/sh","-c",
		"/bin/efi run /efi/loadfile2-initrd-absent.efi && "
		"printf efi-initrd-test > /tmp/efi-initrd-payload && "
		"/bin/efi run --initrd /tmp/efi-initrd-payload /efi/loadfile2-initrd-probe.efi && "
		"/bin/efi run --initrd /tmp/efi-initrd-payload /efi/loadfile2-nested.efi && "
		"/bin/efi run /efi/loadfile2-initrd-absent.efi",
		NULL,
	};
	char*envp[]={"PATH=/bin:/sbin","TERM=linux",NULL};
	task*child=user_task_create_args("efi-loadfile2-initrd",argv[0],argv,envp);
	if(!child)return ENOMEM;
	if(task_start(child)){
		user_task_discard(child);
		return EIO;
	}
	int code=-1;
	if(task_join(child,&code)||code){
		log_error("FAIL: EFI initrd LoadFile2 source and native probe exit %d",code);
		return EIO;
	}
	log_info("EFI initrd LoadFile2 self test done: 1 passed, 0 failed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(efi_loadfile2_initrd,"efi-loadfile2-initrd",
	"EFI initrd LoadFile2 source",loadfile2_initrd_selftest,SELFTEST_EXPLICIT);
