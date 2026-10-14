/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-linux"
#include"linux-private.h"
#include<kernel/core/log.h>

static mutex image_lock=mutex_initiator("kexec-linux-image");
static kexec_linux_image*loaded_image;
static bool loaded;

void kexec_linux_image_destroy(kexec_linux_image*image){
	if(!image)return;
	if(image->plan)(void)kexec_plan_destroy(image->plan);
	free(image);
}

static void install(kexec_linux_image*replacement){
	kexec_linux_image*previous=loaded_image;
	loaded_image=replacement;
	__atomic_store_n(&loaded,replacement!=NULL,__ATOMIC_RELEASE);
	kexec_linux_image_destroy(previous);
}

bool kexec_linux_loaded(void){
	return __atomic_load_n(&loaded,__ATOMIC_ACQUIRE);
}

int kexec_linux_unload(void){
	int error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	install(NULL);
	mutex_unlock(&image_lock);
	return 0;
}

int kexec_linux_load(mm_struct*mm,uintn_t entry,size_t count,uintn_t segments,uintn_t flags){
	uintn_t architecture=flags&KEXEC_ARCH_MASK;
	if(architecture!=KEXEC_ARCH_DEFAULT&&architecture!=KEXEC_ARCH_AARCH64)return EINVAL;
	if(flags&~(KEXEC_ARCH_MASK|KEXEC_ON_CRASH|KEXEC_PRESERVE_CONTEXT|KEXEC_UPDATE_ELFCOREHDR|KEXEC_CRASH_HOTPLUG_SUPPORT))return EINVAL;
	if(count>KEXEC_SEGMENT_MAX)return EINVAL;
	if(flags&~KEXEC_ARCH_MASK)return ENOTSUP;
	if(!count)return kexec_linux_unload();
	if(!mm||!segments)return EFAULT;
	int error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	kexec_linux_image*replacement=NULL;
	error=kexec_linux_build_segments(mm,entry,count,segments,&replacement);
	if(!error)install(replacement);
	else kexec_linux_image_destroy(replacement);
	mutex_unlock(&image_lock);
	return error;
}

int kexec_linux_file_load(mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline,uintn_t flags){
	if(flags&~KEXEC_LINUX_FILE_FLAGS)return EINVAL;
	if(flags&KEXEC_FILE_ON_CRASH)return ENOTSUP;
	if(flags&KEXEC_FILE_UNLOAD)return kexec_linux_unload();
	int error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	kexec_linux_image*replacement=NULL;
	error=kexec_linux_build_file(mm,kernel_fd,initrd_fd,commandline_length,commandline,flags,&replacement);
	if(!error){
		install(replacement);
		if(flags&KEXEC_FILE_DEBUG)log_info("staged Linux Image entry 0x%llx",(unsigned long long)kexec_plan_target(loaded_image->plan)->pc);
	}else kexec_linux_image_destroy(replacement);
	mutex_unlock(&image_lock);
	return error;
}

int kexec_linux_execute(void){
	int error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	if(!loaded_image)error=EINVAL;
	else{
		kexec_plan*plan=loaded_image->plan;
		error=kexec_plan_prepare(plan,&kexec_linux_backend,loaded_image);
		if(!error)error=kexec_plan_quiesce(plan);
		if(!error){
			log_info("executing staged Linux kernel");
			kexec_plan_commit(plan);
		}
	}
	mutex_unlock(&image_lock);
	return error;
}
