/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "exec-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/metadata.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

static unsigned finalized,passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int failing_init(exec_loader*loader){
	loader->userdata=malloc(32);
	return EAGAIN;
}

static int test_fini(exec_loader*loader){
	free(loader->userdata);
	finalized++;
	return 0;
}

static int failing_head(exec_loader*loader){
	(void)loader;
	return EIO;
}

static const exec_loader_handler init_failure={.name="test-init",.init=failing_init,.fini=test_fini};
static const exec_loader_handler head_failure={.name="test-head",.load_head=failing_head,.fini=test_fini};

static int readable_probe(file*f){
	return f->type==FILE_NORMAL&&!strcmp(f->name,"exec-file-access-test")?0:ENOEXEC;
}

static int readable_head(exec_loader*loader){
	return file_has_flag(loader->file,FILE_READ)?0:EACCES;
}

static int readable_prepare(exec_loader*loader,const exec_request*request,exec_image*image){
	(void)loader;
	(void)request;
	(void)image;
	return EAGAIN;
}

REGISTER_EXEC_HANDLER(exec_readable_test){
	.name="test-readable-image",
	.file_access=EXEC_FILE_LOADABLE,
	.probe=readable_probe,
	.load_head=readable_head,
	.prepare=readable_prepare,
};

static void file_access_tests(void){
	const char*path="/exec-file-access-test";
	file*f=NULL;
	exec_image image={0};
	exec_request request={.path=path};
	int r=file_open_mode(NULL,&f,path,FILE_READ|FILE_CREATE|FILE_EXCL,0444);
	check(!r,"create a readable non-executable image fixture");
	if(r)return;
	check(exec_image_prepare_request(&request,&image)==EACCES,"autodetected execve still requires execute permission");
	request.format="elf";
	check(exec_image_prepare_request(&request,&image)==EACCES,"explicit native ELF still requires execute permission");
	request.format="test-readable-image";
	check(exec_image_prepare_request(&request,&image)==EAGAIN,"explicit loadable images reach format preparation without X permission");
	check(!image.mm&&!image.binding,"explicit loader failure leaves no prepared image");
	exec_loader*loader=exec_loader_new(request.format);
	check(loader&&exec_loader_load_path(loader,path)==0,"explicit loader path honors readable-file policy");
	exec_loader_unref(loader);
	file_metadata metadata={.fields=FILE_METADATA_MODE,.mode=0111};
	r=file_set_metadata(f,&metadata);
	check(!r,"remove read permission from the image fixture");
	if(!r){
		task*t=task_current();
		uint32_t uid=t->euid;
		t->euid=1;
		int access=exec_image_prepare_request(&request,&image);
		t->euid=uid;
		check(access==EACCES,"loadable images still require file read permission");
	}
	check(file_remove(f)==0,"remove the permission fixture after loading");
	file_unref(f);
}

static void lifecycle_tests(void){
	exec_loader*loader;
	file*f;
	finalized=0;
	check(exec_loader_new_with(NULL)==NULL&&errno==EINVAL,"reject a null exec handler");
	check(exec_loader_new(NULL)==NULL&&errno==EINVAL,"reject a null handler name");
	check(exec_loader_new_with(&init_failure)==NULL&&errno==EAGAIN,"preserve initialization failure");
	check(finalized==1,"release partial initialization exactly once");
	f=file_new();
	loader=exec_loader_new_with(&head_failure);
	check(f&&loader,"create loader lifetime fixtures");
	if(f&&loader){
		int refs=f->refcnt;
		check(loader->refcnt==1,"a new loader owns its initial reference");
		check(exec_loader_load_file(loader,f)==EIO,"preserve a header read failure");
		check(f->refcnt==refs+1,"pin the file while the loader exists");
		exec_loader_unref(loader);
		loader=NULL;
		check(f->refcnt==refs,"drop the file reference when the loader is released");
	}
	if(loader)exec_loader_unref(loader);
	if(f)file_unref(f);
	check(finalized==2,"finalize a loaded object exactly once");
}

static void elf_tests(void){
	file*f=NULL;
	exec_image image={0};
	char*argv[]={"/usr/bin/esysmgr","--test",NULL};
	char*envp[]={"PATH=/bin","EFI_EXEC_REGRESSION=1",NULL};
	int r;
	check(exec_image_prepare("/missing-exec-image",argv,envp,&image)==ENOENT,"preserve missing executable errors");
	check(!image.mm,"a failed prepare returns no address space");
	check(exec_image_prepare("/",argv,envp,&image)==ENOEXEC,"reject directory execution before probing");
	for(unsigned iteration=0;iteration<3;iteration++){
		r=exec_image_prepare("/usr/bin/esysmgr",argv,envp,&image);
		check(r==0,"prepare the native init image through format dispatch");
		if(r)break;
		check(image.mm&&image.type==EXEC_LINUX_EXEC,"select ELF and create its address space");
		check(image.entry&&image.stack&&!image.args[0],"preserve the Linux ELF entry ABI");
		if(image.mm){
			uintn_t argc=0,pointer=0;
			char argument[16]={0};
			check(mm_copy_from_user(image.mm,&argc,image.stack,sizeof(argc))==0&&argc==2,"preserve argc on the ELF stack");
			r=mm_copy_from_user(image.mm,&pointer,image.stack+2*sizeof(uintn_t),sizeof(pointer));
			check(!r&&!mm_copy_str_from_user(image.mm,argument,pointer,sizeof(argument))&&!strcmp(argument,"--test"),"preserve argv on the ELF stack");
		}
		exec_image_discard(&image);
		check(!image.mm&&!image.entry,"release and reset a prepared image");
	}
	if(file_open(NULL,&f,"/usr/bin/esysmgr",FILE_ROX)==0){
		int refs=f->refcnt;
		exec_loader*loader=exec_loader_new_file(f);
		check(loader&&f->refcnt==refs+1,"a probed loader keeps the executable open");
		exec_loader_unref(loader);
		check(f->refcnt==refs,"probed loader cleanup balances file references");
		file_unref(f);
	}else check(false,"open init for reference checks");
}

static bool premature_mm;

static int unpublished_attach(exec_binding*binding,task*owner){
	(void)binding;
	premature_mm=owner->mm!=NULL;
	return EAGAIN;
}

static void unpublished_release(exec_binding*binding,task*owner){
	(void)binding;
	(void)owner;
}

static void publication_tests(void){
	const exec_binding_ops ops={.attach=unpublished_attach,.release=unpublished_release};
	exec_binding binding={.ops=&ops};
	exec_image image={.mm=mm_new(),.entry=0x10000,.stack=0x20000,
		.binding=&binding,.set_uid=true,.uid=1000};
	if(!image.mm){check(false,"allocate the initial exec publication fixture");return;}
	task*child=user_task_create_image("exec-publication-probe",&image);
	premature_mm=true;
	int error=child?task_start(child):ENOMEM,status=0;
	if(!error)error=task_join(child,&status);
	else if(child)user_task_discard(child);
	check(!error&&status==EAGAIN&&!premature_mm,
		"initial exec does not publish its mm before installing final credentials");
	exec_image_discard(&image);
}

static int exec_selftest(void){
	passed=failed=0;
	lifecycle_tests();
	file_access_tests();
	publication_tests();
	elf_tests();
	log_info("exec self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(exec,"exec","execution format dispatch self test",exec_selftest,SELFTEST_DEFAULT);
