/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-exec"
#include"execution-private.h"

efi_status efi_service_protocol(efi_execution*image,unsigned service,const uint64_t*args){
	efi_guid guid;
	uintn_t handle=service==37?image->metadata:args[0];
	uintn_t guid_pointer=service==37?args[0]:args[1];
	uintn_t output=args[2],interface=0;
	efi_domain*domain=image->domain;
	list*l;
	if(mm_copy_from_user(domain->mm,&guid,guid_pointer,sizeof(guid)))return EFI_INVALID_PARAMETER;
	if(service==32&&args[5]!=EFI_OPEN_PROTOCOL_GET_PROTOCOL&&args[5]!=EFI_OPEN_PROTOCOL_TEST_PROTOCOL)return EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&domain->lock);
	if(!memcmp(&guid,&gEfiLoadedImageProtocolGuid,sizeof(guid))){
		if((l=list_first(domain->images)))do{
			container_val(candidate,l,efi_execution,node);
			if(candidate->metadata==handle){
				interface=candidate->metadata;
				break;
			}
		}while((l=list_next(l)));
	}else if(!memcmp(&guid,&gEfiSimpleTextOutProtocolGuid,sizeof(guid))){
		uintn_t first=domain->tables+offsetof(efi_execution_tables,output);
		if(service==37||handle==first||handle==first+sizeof(efi_simple_text_output_protocol))interface=service==37?first:handle;
	}
	mutex_unlock(&domain->lock);
	if(!interface)return EFI_NOT_FOUND;
	if(service==32&&args[5]==EFI_OPEN_PROTOCOL_TEST_PROTOCOL)return EFI_SUCCESS;
	return mm_copy_to_user(domain->mm,output,&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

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
	}else if(service==16||service==32||service==37){
		status=efi_service_protocol(image,service,cpu->gregs);
	}else if(service==21){
		status=efi_service_configuration(image,cpu->gregs);
	}else if(service>=EFI_SVC_TEXT_BASE&&service<EFI_SVC_TEXT_BASE+9){
		status=efi_service_console(image,service-EFI_SVC_TEXT_BASE,cpu->gregs);
	}else if(service==28){
		task_msleep(cpu->x0/1000+(cpu->x0%1000!=0));
		status=EFI_SUCCESS;
	}else if(service==EFI_SVC_RS_BASE+10){
		efi_execution_abort(image,cpu->elr,"ResetSystem");
		task_exit(0);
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
