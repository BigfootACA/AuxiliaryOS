/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-image"
#include"execution-private.h"
#include"image-return.h"
#include"../providers/call-private.h"
#include"../domain/memory-arena.h"
#include<platform.h>

void efi_execution_images_release(efi_execution*image){
	while(image->call_depth){
		efi_image_call*call=&image->calls[--image->call_depth];
		free(call->guest.continuation.handles);
		if(call->ops&&call->ops->release)call->ops->release(call->data);
		if(call->stack)efi_domain_free_owned(image->domain,call->stack,EFI_IMAGE_STACK_PAGES);
		if(call->type!=EFI_IMAGE_CALL_GUEST)efi_image_detach(call->target);
		efi_provider_stub_call_put(image->domain,call->code_provider,call->code_provider_background);
		efi_image_call_put(call->code_target);
		efi_image_call_put(call->target);
	}
	if(image->root){
		mutex_lock_uninterruptible(&image->domain->lock);
		bool resident=image->returned&&image->root->state==EFI_IMAGE_RESIDENT;
		mutex_unlock(&image->domain->lock);
		if(!resident)efi_image_detach(image->root);
		efi_image_call_put(image->root);
		image->root=NULL;
	}
	image->current=NULL;
}

#if defined(HAVE_cpu_context_aarch64)
static efi_status claim_call(efi_execution*image,efi_image_record*record,efi_image_call_type type,uintn_t*function){
	efi_domain*domain=image->domain;
	efi_status status=EFI_SUCCESS;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if(type==EFI_IMAGE_CALL_START){
		if(record->state!=EFI_IMAGE_LOADED)status=EFI_INVALID_PARAMETER;
		else{
			efi_image_state_set(record,EFI_IMAGE_RUNNING);
			*function=record->entry;
		}
	}else if(record->state==EFI_IMAGE_LOADED){
		efi_image_state_set(record,EFI_IMAGE_DEAD);
		*function=0;
	}else if(record->state!=EFI_IMAGE_RESIDENT||record->calls)status=EFI_ACCESS_DENIED;
	else{
		efi_loaded_image_protocol loaded;
		if(mm_copy_from_user(domain->mm,&loaded,record->loaded_interface,sizeof(loaded)))status=EFI_INVALID_PARAMETER;
		else if(!loaded.unload)status=EFI_UNSUPPORTED;
		else if(!efi_guest_address_valid(domain->mm,(uintn_t)loaded.unload))status=EFI_INVALID_PARAMETER;
		else{
			efi_image_state_set(record,EFI_IMAGE_UNLOADING);
			*function=(uintn_t)loaded.unload;
		}
	}
	if(status==EFI_SUCCESS&&*function)record->calls++;
	mutex_unlock(&domain->lock);
	return status;
}

static efi_status begin_call(efi_execution*image,task*owner,cpu_context*context,efi_image_call_type type){
	cpu_context_aarch64*cpu=&context->arm64;
	uintn_t handle=cpu->x0,exit_size=cpu->x1,exit_data=cpu->x2,function=0;
	if(type==EFI_IMAGE_CALL_START&&image->tpl!=TPL_APPLICATION)return EFI_UNSUPPORTED;
	if(type==EFI_IMAGE_CALL_UNLOAD&&image->tpl>TPL_CALLBACK)return EFI_UNSUPPORTED;
	if(image->call_depth>=EFI_IMAGE_CALL_DEPTH)return EFI_OUT_OF_RESOURCES;
	if(type==EFI_IMAGE_CALL_START&&exit_data){
		if(!efi_service_protocol_output(image->domain->mm,exit_size,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
		if(!efi_service_protocol_output(image->domain->mm,exit_data,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	}
	efi_image_record*record=efi_image_find_get(image->domain,handle);
	if(!record)return EFI_INVALID_PARAMETER;
	efi_status status=claim_call(image,record,type,&function);
	if(status!=EFI_SUCCESS){
		efi_image_unref(record);
		return status;
	}
	if(!function){
		efi_image_detach(record);
		efi_image_unref(record);
		return EFI_SUCCESS;
	}
	efi_image_call*call=&image->calls[image->call_depth++];
	efi_guest_save(image,owner,context,&call->guest);
	call->target=record;
	call->type=type;
	call->callback_depth=image->callback_depth;
	call->handle_key=efi_protocol_sequence_get(image->domain);
	if(type==EFI_IMAGE_CALL_START)call->exit_size=exit_size,call->exit_data=exit_data;
	image->current=record;
	memzero(cpu->gregs,sizeof(cpu->gregs));
	memzero(cpu->vregs,sizeof(cpu->vregs));
	cpu->fpsr=cpu->fpcr=0;
	cpu->x0=record->metadata;
	cpu->x1=image->domain->tables;
	cpu->sp=record->stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE;
	cpu->elr=function;
	cpu->lr=efi_stub_address(image->domain,EFI_SVC_IMAGE_CALL_RETURN);
	owner->user_tls=0;
	arm_write_tpidr(0);
	return EFI_SUCCESS;
}

static efi_status exit_snapshot(efi_execution*image,uintn_t address,size_t size,void**output){
	efi_domain*domain=image->domain;
	if(!address)return EFI_SUCCESS;
	if(size<sizeof(char16)||size>EFI_PATH_MAX_BYTES)return EFI_INVALID_PARAMETER;
	void*bytes=malloc(size);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_status status=EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_page_record*allocation=efi_pool_record_locked(domain,address);
	if(allocation&&size<=allocation->length*PAGE_SIZE&&!mm_copy_from_user(domain->mm,bytes,address,size))status=EFI_SUCCESS;
	mutex_unlock(&domain->lock);
	if(status==EFI_SUCCESS){
		status=EFI_INVALID_PARAMETER;
		for(size_t at=0;at+sizeof(char16)<=size;at+=sizeof(char16)){
			char16 unit;
			memcpy(&unit,(uint8_t*)bytes+at,sizeof(unit));
			if(!unit){
				status=EFI_SUCCESS;
				break;
			}
		}
	}
	if(status==EFI_SUCCESS)*output=bytes;
	else free(bytes);
	return status;
}

static efi_status copy_exit_output(efi_execution*image,efi_image_call*call,const void*data,size_t size){
	if(!call->exit_data)return EFI_SUCCESS;
	uintn_t address=0,length=size;
	if(size){
		efi_status status=efi_domain_allocate_pool(image->domain,efi_bs_data,size,&address);
		if(status!=EFI_SUCCESS)return status;
		memcpy((void*)mm_phys_to_virt(address),data,size);
	}
	mm_struct*mm=image->domain->mm;
	if(mm_copy_to_user(mm,call->exit_size,&length,sizeof(length))||mm_copy_to_user(mm,call->exit_data,&address,sizeof(address))){
		if(address)efi_domain_free_pool(image->domain,address);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static void finish_record(efi_image_record*record,efi_status status,bool unload){
	bool resident=!unload&&record->subsystem!=SUBSYS_EFI_APP&&!(status&MAX_BIT);
	if(resident){
		mutex_lock_uninterruptible(&record->domain->lock);
		efi_image_state_set(record,EFI_IMAGE_RESIDENT);
		mutex_unlock(&record->domain->lock);
		wait_queue_wake_all(&record->domain->event_wait);
	}else efi_image_detach(record);
}

static efi_status finish_call(efi_execution*image,task*owner,cpu_context*context,efi_status result,const void*data,size_t size){
	efi_image_call*call=&image->calls[image->call_depth-1];
	uint64_t key=call->handle_key;
	bool connect=call->type==EFI_IMAGE_CALL_START&&call->target->subsystem!=SUBSYS_EFI_APP;
	if(call->type==EFI_IMAGE_CALL_UNLOAD){
		if(result&MAX_BIT){
			mutex_lock_uninterruptible(&image->domain->lock);
			efi_image_state_set(call->target,EFI_IMAGE_RESIDENT);
			mutex_unlock(&image->domain->lock);
			wait_queue_wake_all(&image->domain->event_wait);
		}else finish_record(call->target,result,true);
	}else{
		efi_status status=copy_exit_output(image,call,data,size);
		if(status!=EFI_SUCCESS)return status;
		finish_record(call->target,result,false);
	}
	efi_execution_callbacks_unwind(image,call->callback_depth);
	efi_guest_restore(image,owner,context,&call->guest);
	context->arm64.x0=result;
	efi_image_call_put(call->target);
	memzero(call,sizeof(*call));
	image->call_depth--;
	if(connect)(void)efi_image_connections_begin(image,owner,context,key,result,false);
	return EFI_SUCCESS;
}

static efi_status finish_image(efi_execution*image,task*owner,cpu_context*context,efi_service_id service,bool*transitioned){
	cpu_context_aarch64*cpu=&context->arm64;
	efi_image_return arguments=efi_image_return_decode(cpu->gregs,service==EFI_SVC_EXIT);
	efi_status result=arguments.status;
	void*data=NULL;
	size_t size=0;
	if(service==EFI_SVC_EXIT){
		efi_image_record*record=efi_image_find_get(image->domain,arguments.handle);
		if(!record)return EFI_INVALID_PARAMETER;
		mutex_lock_uninterruptible(&image->domain->lock);
		bool unstarted=record->state==EFI_IMAGE_LOADED;
		if(unstarted)efi_image_state_set(record,EFI_IMAGE_DEAD);
		mutex_unlock(&image->domain->lock);
		if(unstarted){
			efi_image_detach(record);
			efi_image_unref(record);
			return EFI_SUCCESS;
		}
		bool current=record==image->current;
		efi_image_unref(record);
		if(!current)return EFI_INVALID_PARAMETER;
		if(result!=EFI_SUCCESS&&arguments.size&&arguments.data){
			efi_status status=exit_snapshot(image,arguments.data,arguments.size,&data);
			if(status!=EFI_SUCCESS)return status;
			size=arguments.size;
		}
	}
	if(image->call_depth){
		efi_image_call*call=&image->calls[image->call_depth-1];
		if(call->target!=image->current||call->type!=EFI_IMAGE_CALL_START){
			free(data);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=finish_call(image,owner,context,result,data,size);
		*transitioned=status==EFI_SUCCESS;
		free(data);
		return status;
	}
	if(!image->root||image->current!=image->root){free(data);return EFI_INVALID_PARAMETER;}
	owner->image_status=result;
	owner->image_status_valid=true;
	owner->image_exit_data_size=0;
	if(data&&size){
		bool truncated=size>sizeof(owner->image_exit_data);
		if(size>sizeof(owner->image_exit_data))size=sizeof(owner->image_exit_data);
		memcpy(owner->image_exit_data,data,size);
		if(truncated)memset(owner->image_exit_data+size-sizeof(char16),0,sizeof(char16));
		owner->image_exit_data_size=(uint16_t)size;
	}
	free(data);
	image->returned=true;
	finish_record(image->root,result,false);
	log_info("image 0x%"FMT_HN" returned status 0x%"FMT_H64,image->root->metadata,(uint64_t)result);
	if(image->root->subsystem!=SUBSYS_EFI_APP&&efi_image_connections_begin(image,owner,context,image->handle_key,result,true)){
		*transitioned=true;
		return EFI_SUCCESS;
	}
	task_exit((result&MAX_BIT)?1:0);
}
#endif

bool efi_service_image(efi_execution*image,task*owner,efi_service_id service,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	efi_status status=EFI_UNSUPPORTED;
	switch(service){
		case EFI_SVC_START_IMAGE:case EFI_SVC_UNLOAD_IMAGE:{
			unsigned depth=image->call_depth;
			efi_image_call_type type=service==EFI_SVC_START_IMAGE?EFI_IMAGE_CALL_START:EFI_IMAGE_CALL_UNLOAD;
			status=begin_call(image,owner,context,type);
			if(image->call_depth!=depth)return true;
			break;
		}
		case EFI_SVC_IMAGE_CALL_RETURN:{
			uintn_t expected=efi_stub_address(image->domain,EFI_SVC_IMAGE_CALL_RETURN)+2*sizeof(uint32_t);
			if(!image->call_depth||cpu->elr!=expected||image->callback_depth!=image->calls[image->call_depth-1].callback_depth){
				status=EFI_INVALID_PARAMETER;
				break;
			}
			if(image->calls[image->call_depth-1].type==EFI_IMAGE_CALL_UNLOAD){
				status=finish_call(image,owner,context,cpu->x0,NULL,0);
				if(status==EFI_SUCCESS)return true;
				break;
			}
			if(image->calls[image->call_depth-1].type==EFI_IMAGE_CALL_GUEST){
				unsigned call_slot=--image->call_depth;
				efi_image_call*call=&image->calls[call_slot];
				const efi_guest_call_ops*ops=call->ops;
				void*data=call->data;
				uintn_t stack=call->stack;
				efi_provider_instance*code_provider=call->code_provider;
				bool code_provider_background=call->code_provider_background;
				efi_image_record*code_target=call->code_target;
				efi_image_record*target=call->target;
				efi_status result=cpu->x0;
				efi_guest_restore(image,owner,context,&call->guest);
				ops->complete(image,owner,context,data,result);
				if(stack)efi_domain_free_owned(image->domain,stack,EFI_IMAGE_STACK_PAGES);
				efi_provider_stub_call_put(image->domain,code_provider,code_provider_background);
				efi_image_call_put(code_target);
				efi_image_call_put(target);
				if(image->call_depth==call_slot)memzero(call,sizeof(*call));
				return true;
			}
			/* The entry-point return and explicit Exit share application semantics. */
			service=EFI_SVC_RETURN;
			__attribute__((fallthrough));
		}
		case EFI_SVC_RETURN:case EFI_SVC_EXIT:{
			bool transitioned=false;
			status=finish_image(image,owner,context,service,&transitioned);
			if(transitioned)return true;
			break;
		}
		default:break;
	}
	cpu->x0=status;
	return true;
#else
	(void)image;
	(void)owner;
	(void)service;
	(void)context;
	return false;
#endif
}
