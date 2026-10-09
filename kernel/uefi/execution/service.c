/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-exec"
#include"execution-private.h"

bool efi_execution_syscall(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	cpu_context_aarch64*cpu=&context->arm64;
	efi_status status=EFI_UNSUPPORTED;
	unsigned service;
	bool live;
	if((cpu->esr&0xFFFF)!=EFI_SVC_IMMEDIATE){
		cpu->x0=(uint64_t)-ENOSYS;
		return true;
	}
	if(cpu->x8>=EFI_SVC_COUNT){
		cpu->x0=EFI_UNSUPPORTED;
		return true;
	}
	service=cpu->x8;
	mutex_lock_uninterruptible(&image->domain->lock);
	live=image->domain->state==EFI_DOMAIN_LIVE;
	mutex_unlock(&image->domain->lock);
	if(!live)task_exit_signal(SIGKILL);
	if(service==EFI_SVC_RETURN||service==24){
		uint64_t result=service==EFI_SVC_RETURN?cpu->x0:cpu->x1;
		if(service==24&&cpu->x0!=image->metadata){
			cpu->x0=EFI_INVALID_PARAMETER;
			return true;
		}
		owner->image_status=result;
		owner->image_status_valid=true;
		image->returned=true;
		log_info("image 0x%"FMT_HN" returned status 0x%"FMT_H64,image->metadata,result);
		task_exit((result&MAX_BIT)?1:0);
	}
	if(service==0){
		status=image->tpl;
		if(cpu->x0<=TPL_HIGH_LEVEL)image->tpl=cpu->x0;
	}else if(service==1){
		if(cpu->x0<=TPL_HIGH_LEVEL)image->tpl=cpu->x0;
		status=EFI_SUCCESS;
	}else if(service==2||service==3||service==5||service==6||(service>=40&&service<=42)){
		status=efi_service_memory(image,service,cpu->gregs);
	}else if(service==4){
		status=efi_service_memory_map(image,cpu->gregs);
	}else if(service==13||service==14||service==15||service==16||service==19||service==32||service==36||service==37){
		status=efi_service_protocol(image,service,cpu->gregs);
	}else if(service==EFI_SVC_RS_BASE+10){
		efi_execution_abort(image,cpu->elr,"ResetSystem");
		task_exit(0);
	}else if((service>=7&&service<=12)||service==43){
		status=efi_service_event(image,service,cpu->gregs);
	}else if(service>=EFI_SVC_RS_BASE&&service<=EFI_SVC_RS_BASE+13){
		status=efi_service_runtime(image,service,cpu->gregs);
	}else if(service==21){
		status=efi_service_configuration(image,cpu->gregs);
	}else if(service>=EFI_SVC_TEXT_BASE&&service<EFI_SVC_TEXT_BASE+9){
		status=efi_service_console(image,service-EFI_SVC_TEXT_BASE,cpu->gregs);
	}else if(service==28){
		task_msleep(cpu->x0/1000+(cpu->x0%1000!=0));
		status=EFI_SUCCESS;
	}
	cpu->x0=status;
	return true;
#else
	(void)binding;
	(void)owner;
	(void)context;
	return false;
#endif
}
