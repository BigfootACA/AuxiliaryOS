/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-linux"
#include"linux-private.h"
#include<kernel/core/log.h>
#include<kernel/mm/inventory.h>

static mutex image_lock=mutex_initiator("kexec-linux-image");
static kexec_linux_image*loaded_image;
static bool loaded;
static bool crash_loaded;
static uint64_t generation;
static spinlock observer_lock=spinlock_initiator;
static kexec_linux_observer observer;
static void*observer_context;

void kexec_linux_image_destroy(kexec_linux_image*image){
	if(!image)return;
	if(image->plan)(void)kexec_plan_destroy(image->plan);
	free(image);
}

static void install(kexec_linux_image*replacement,uintn_t flags,uint64_t entry){
	kexec_linux_image*previous=loaded_image;
	if(replacement){
		replacement->generation=++generation;
		replacement->flags=flags;
		replacement->entry=entry;
	}
	loaded_image=replacement;
	__atomic_store_n(&loaded,replacement!=NULL,__ATOMIC_RELEASE);
	kexec_linux_image_destroy(previous);
}

static void notify(void){
	spinlock_lock(&observer_lock);
	kexec_linux_observer callback=observer;
	void*context=observer_context;
	spinlock_unlock(&observer_lock);
	if(callback)callback(context);
}

bool kexec_linux_loaded(void){
	return __atomic_load_n(&loaded,__ATOMIC_ACQUIRE);
}

bool kexec_linux_crash_loaded(void){
	return __atomic_load_n(&crash_loaded,__ATOMIC_ACQUIRE);
}

void kexec_linux_status_get(kexec_linux_status*status){
	if(!status)return;
	mutex_lock_uninterruptible(&image_lock);
	*status=(kexec_linux_status){
		.loaded=loaded_image!=NULL,
		.crash_loaded=crash_loaded,
		.generation=generation,
	};
	if(loaded_image){
		status->arch="arm64";
		status->entry_valid=true;
		status->entry=loaded_image->entry;
	}
	mutex_unlock(&image_lock);
}

void kexec_linux_set_observer(kexec_linux_observer callback,void*context){
	spinlock_lock(&observer_lock);
	observer=callback;
	observer_context=context;
	spinlock_unlock(&observer_lock);
}

int kexec_linux_unload(void){
	int error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	install(NULL,0,0);
	mutex_unlock(&image_lock);
	notify();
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
	int error=security_locked_down(LOCKDOWN_KEXEC);
	if(!error)error=security_kernel_load_data(READING_KEXEC_IMAGE,NULL,0);
	if(error)return error;
	error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	kexec_linux_image*replacement=NULL;
	error=kexec_linux_build_segments(mm,entry,count,segments,&replacement);
	if(!error)install(replacement,flags,entry);
	else kexec_linux_image_destroy(replacement);
	mutex_unlock(&image_lock);
	if(!error)notify();
	return error;
}

int kexec_linux_file_load(mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline,uintn_t flags){
	if(flags&~KEXEC_LINUX_FILE_FLAGS)return EINVAL;
	if(flags&KEXEC_FILE_ON_CRASH)return ENOTSUP;
	if(flags&KEXEC_FILE_UNLOAD)return kexec_linux_unload();
	int error=security_locked_down(LOCKDOWN_KEXEC);
	if(error)return error;
	error=mutex_trylock(&image_lock);
	if(error)return EBUSY;
	kexec_linux_image*replacement=NULL;
	error=kexec_linux_build_file(mm,kernel_fd,initrd_fd,commandline_length,commandline,flags,&replacement);
	if(!error){
		uint64_t entry=kexec_plan_target(replacement->plan)->pc;
		install(replacement,flags,entry);
		if(flags&KEXEC_FILE_DEBUG)log_info("staged Linux Image entry 0x%llx",(unsigned long long)kexec_plan_target(loaded_image->plan)->pc);
	}else kexec_linux_image_destroy(replacement);
	mutex_unlock(&image_lock);
	if(!error)notify();
	return error;
}

#if defined(__aarch64__)
void kexec_linux_test_install(uint64_t wanted,uintn_t flags,uint64_t entry){
	kexec_linux_image*image=zalloc(sizeof(*image));
	if(!image)return;
	mutex_lock_uninterruptible(&image_lock);
	kexec_linux_image*previous=loaded_image;
	image->generation=wanted;
	image->flags=flags;
	image->entry=entry;
	loaded_image=image;
	generation=wanted;
	__atomic_store_n(&loaded,true,__ATOMIC_RELEASE);
	kexec_linux_image_destroy(previous);
	mutex_unlock(&image_lock);
	notify();
}

void kexec_linux_test_clear(void){
	mutex_lock_uninterruptible(&image_lock);
	install(NULL,0,0);
	mutex_unlock(&image_lock);
	notify();
}
#endif

int kexec_linux_execute(void){
	int error=mutex_trylock(&image_lock);
	if(error){
		log_warn("cannot execute: the staged image is in use");
		return EBUSY;
	}
	if(!loaded_image)error=EINVAL;
	else if(loaded_image->reservation_tracked&&
		loaded_image->reservation_generation!=kexec_reserved_generation())error=ESTALE;
	else if(loaded_image->physical_reservation_tracked&&
		mm_phy_reservation_generation()!=loaded_image->physical_reservation_generation)error=ESTALE;
	else{
		kexec_plan*plan=loaded_image->plan;
		loaded_image->step="plan claim";
		error=kexec_plan_prepare(plan,&kexec_linux_backend,loaded_image);
		if(!error)error=kexec_plan_quiesce(plan);
		if(error)log_warn("cannot execute: %s failed: %s",loaded_image->step,strerror(error));
		else{
			log_info("executing staged Linux kernel");
			kexec_plan_commit(plan);
		}
	}
	mutex_unlock(&image_lock);
	return error;
}
