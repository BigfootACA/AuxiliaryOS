/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dispatch-private.h"
#include"../../domain/event-private.h"

extern const efi_guid gEfiEventDxeDispatchGuid;

static void drop_children(dxe_dispatch_operation*operation,bool remove){
	while(remove&&operation->child_count){
		uintn_t child=operation->children[--operation->child_count];
		(void)efi_firmware_volume_remove(operation->state->domain,child);
	}
	free(operation->children);
	operation->children=NULL;
	operation->child_count=operation->child_capacity=0;
}

static efi_status track_child(dxe_dispatch_operation*operation,uintn_t child){
	if(operation->child_count==operation->child_capacity){
		size_t capacity=operation->child_capacity?operation->child_capacity*2:2;
		if(capacity>EFI_DXE_DRIVER_LIMIT)return EFI_OUT_OF_RESOURCES;
		uintn_t*children=realloc(operation->children,capacity*sizeof(*children));
		if(!children)return EFI_OUT_OF_RESOURCES;
		operation->children=children;
		operation->child_capacity=capacity;
	}
	operation->children[operation->child_count++]=child;
	return EFI_SUCCESS;
}

static void clear_source(dxe_dispatch_operation*operation){
	efi_dxe_drop_pool(operation);
	if(operation->guest_path)(void)efi_domain_free_owned(operation->state->domain,operation->guest_path,operation->guest_path_pages);
	operation->guest_path=0;
	free(operation->path);
	operation->path=NULL;
	vfree(operation->bytes);
	operation->bytes=NULL;
	operation->driver=NULL;
	drop_children(operation,false);
}

static void release(efi_domain*domain,void*data,void*context){
	(void)data;
	dxe_dispatch_operation*operation=context;
	clear_source(operation);
	efi_image_call_put(operation->producer);
	drop_children(operation,false);
	free(operation->volumes);
	vfree(operation->apriori);
	if(operation->parameters)(void)efi_domain_free_owned(domain,operation->parameters,1);
	operation->state->dispatching=false;
	free(operation);
}

static bool source_unchanged(dxe_dispatch_operation*operation){
	efi_domain*domain=operation->state->domain;
	if(!efi_dxe_volume_unchanged(operation->state,&operation->driver->source))return false;
	efi_protocol_view view;
	if(efi_protocol_view_get(domain,operation->driver->volume,&gEfiDevicePathProtocolGuid,&view)!=EFI_SUCCESS||
		view.interface!=operation->path_view.interface||view.sequence!=operation->path_view.sequence)return false;
	void*path=NULL;
	size_t size=0;
	efi_status status=efi_protocol_read_path(domain,view.interface,&path,&size);
	bool same=status==EFI_SUCCESS&&size==operation->matched+sizeof(efi_device_path_protocol)&&
		!memcmp(path,operation->path,operation->matched);
	free(path);
	return same;
}

static efi_status prepare_path(dxe_dispatch_operation*operation){
	efi_domain*domain=operation->state->domain;
	efi_status status=efi_protocol_view_get(domain,operation->driver->volume,&gEfiDevicePathProtocolGuid,&operation->path_view);
	if(status!=EFI_SUCCESS)return status;
	void*path=NULL;
	size_t size=0;
	status=efi_protocol_read_path(domain,operation->path_view.interface,&path,&size);
	if(status!=EFI_SUCCESS)return status;
	bool multiple=false;
	size_t parsed=0;
	if(efi_path_validate(path,size,&parsed,&multiple)||parsed!=size||multiple){
		free(path);
		return EFI_UNSUPPORTED;
	}
	operation->matched=size-sizeof(efi_device_path_protocol);
	operation->path_size=size+sizeof(media_fw_vol_filepath_device_path);
	operation->path=malloc(operation->path_size);
	if(!operation->path){
		free(path);
		return EFI_OUT_OF_RESOURCES;
	}
	memcpy(operation->path,path,operation->matched);
	free(path);
	media_fw_vol_filepath_device_path file={
		.header={MEDIA_DEVICE_PATH,MEDIA_PIWG_FW_FILE_DP,sizeof(file)},
		.fv_file_name=operation->driver->name,
	};
	memcpy((uint8_t*)operation->path+operation->matched,&file,sizeof(file));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy((uint8_t*)operation->path+operation->matched+sizeof(file),&end,sizeof(end));
	operation->guest_path_pages=round_up(operation->path_size,PAGE_SIZE)/PAGE_SIZE;
	status=efi_domain_allocate_owned(domain,efi_bs_data,operation->guest_path_pages,VM_READ|VM_WRITE,&operation->guest_path);
	if(status==EFI_SUCCESS&&mm_copy_to_user(domain->mm,operation->guest_path,operation->path,operation->path_size))status=EFI_INVALID_PARAMETER;
	return status;
}

static void failed(dxe_dispatch_operation*operation,efi_status status){
	efi_dxe_driver*driver=operation->driver;
	drop_children(operation,true);
	driver->result=status;
	driver->state=EFI_DXE_FAILED;
	if(driver->image){
		efi_image_detach(driver->image);
		efi_image_unref(driver->image);
		driver->image=NULL;
	}
}

static efi_status start(efi_provider_call*call,dxe_dispatch_operation*operation){
	efi_dxe_driver*driver=operation->driver;
	efi_status status=efi_security_image_policy(operation->state->domain);
	if(status!=EFI_SUCCESS)return status;
	if(!driver->image||driver->image->state!=EFI_IMAGE_LOADED)return EFI_MEDIA_CHANGED;
	driver->image_handle=driver->image->metadata;
	operation->phase=DXE_START_IMAGE;
	uintn_t args[]={driver->image->metadata,0,0};
	uintn_t function=operation->state->domain->stubs+EFI_SVC_START_IMAGE*EFI_STUB_SIZE;
	return efi_dxe_dispatch_call(call,operation,function,args,ARRAY_SIZE(args));
}

static efi_status authenticate(efi_provider_call*call,dxe_dispatch_operation*operation){
	efi_domain*domain=operation->state->domain;
	efi_status status=efi_protocol_view_first(domain,&gEfiSecurityArchProtocolGuid,&operation->security);
	if(status!=EFI_SUCCESS)return status;
	efi_security_arch_protocol protocol;
	if(mm_copy_from_user(domain->mm,&protocol,operation->security.interface,sizeof(protocol)))return EFI_INVALID_PARAMETER;
	operation->phase=DXE_AUTHENTICATE;
	uintn_t args[]={operation->security.interface,operation->driver->authentication,operation->guest_path};
	return efi_dxe_dispatch_call(call,operation,(uintn_t)protocol.file_authentication_state,args,ARRAY_SIZE(args));
}

static efi_status materialize(efi_provider_call*call,dxe_dispatch_operation*operation){
	efi_dxe_state*state=operation->state;
	uint32_t authentication=0;
	efi_status status=efi_dxe_take_pool(operation,&operation->bytes,&operation->bytes_size,&authentication);
	if(status!=EFI_SUCCESS)return status;
	operation->driver->authentication|=authentication;
	if(!operation->bytes_size)return EFI_LOAD_ERROR;
	if(operation->phase!=DXE_READ_VOLUME){
		uintn_t output=operation->parameters+offsetof(dxe_dispatch_parameters,image);
		status=efi_image_load_bytes(
			state->domain,state->core->metadata,operation->path,operation->path_size,operation->bytes,operation->bytes_size,
			operation->driver->volume,operation->matched,output
		);
		vfree(operation->bytes);
		operation->bytes=NULL;
		if(status!=EFI_SUCCESS)return status;
		uintn_t handle=*(uintn_t*)mm_phys_to_virt(output);
		operation->driver->image=efi_image_find_get(state->domain,handle);
		if(!operation->driver->image)return EFI_MEDIA_CHANGED;
		operation->driver->image_handle=operation->driver->image->metadata;
		if(operation->driver->image->subsystem!=SUBSYS_EFI_BS_DXE&&operation->driver->image->subsystem!=SUBSYS_EFI_RT_DXE)
			return EFI_UNSUPPORTED;
	}
	return authenticate(call,operation);
}

/* Queue construction runs once after each complete discovery pass. Subsequent
 * callbacks drain that queue; a batch then signals PI notification and rescans. */
efi_status efi_dxe_dispatch_advance(efi_provider_call*call,dxe_dispatch_operation*operation){
	efi_dxe_state*state=operation->state;
	if(operation->cursor>=operation->count&&operation->phase<=DXE_SCAN_DEPENDENCY){
		efi_status status=efi_dxe_queue_ready(state);
		if(status!=EFI_SUCCESS)return status;
	}
	clear_source(operation);
	while(state->queue){
		efi_dxe_driver*driver=state->queue;
		state->queue=driver->queued;
		driver->queued=NULL;
		operation->driver=driver;
		operation->instance=0;
		efi_status status=EFI_MEDIA_CHANGED;
		if(efi_dxe_volume_unchanged(state,&driver->source))status=prepare_path(operation);
		if(status==EFI_SUCCESS)status=efi_security_image_policy(state->domain);
		if(status==EFI_SUCCESS){
			if(driver->image&&driver->trusted)status=start(call,operation);
			else{
				bool volume=driver->file_type==EFI_FV_FILE_VOLUME_IMAGE;
				operation->phase=volume?DXE_READ_VOLUME:DXE_READ_IMAGE;
				status=efi_dxe_read_section(call,operation,&driver->source,&driver->name,volume?EFI_SECTION_VOLUME_IMAGE:EFI_SECTION_PE32);
			}
		}
		if(efi_provider_call_pending(call))return status;
		failed(operation,status);
		clear_source(operation);
	}
	if(operation->round_ran){
		operation->round_ran=false;
		efi_events_signal_group(state->domain,&gEfiEventDxeDispatchGuid);
		operation->phase=DXE_NOTIFY;
		uintn_t zero=0;
		return efi_dxe_dispatch_call(call,operation,state->domain->stubs+EFI_SVC_STALL*EFI_STUB_SIZE,&zero,1);
	}
	if(efi_protocol_sequence_get(state->domain)!=operation->scan_sequence)return efi_dxe_dispatch_scan(call,operation);
	state->scan_complete=true;
	state->scan_sequence=operation->scan_sequence;
	return operation->ran?EFI_SUCCESS:EFI_NOT_FOUND;
}

static efi_status resume(efi_provider_call*call,void*data,void*context,efi_status status){
	(void)data;
	dxe_dispatch_operation*operation=context;
	efi_image_call_put(operation->producer);
	operation->producer=NULL;
	if(operation->phase<=DXE_SCAN_DEPENDENCY)return efi_dxe_scan_resume(call,operation,status);
	if(operation->phase==DXE_NOTIFY)return efi_dxe_dispatch_scan(call,operation);
	efi_dxe_driver*driver=operation->driver;
	if(operation->phase==DXE_START_IMAGE){
		driver->state=status&MAX_BIT?EFI_DXE_FAILED:EFI_DXE_STARTED;
		driver->result=status;
		if(status&MAX_BIT)drop_children(operation,true);
		else drop_children(operation,false);
		efi_image_unref(driver->image);
		driver->image=NULL;
		operation->ran=operation->round_ran=true;
		return efi_dxe_dispatch_advance(call,operation);
	}
	if(!source_unchanged(operation))status=EFI_MEDIA_CHANGED;
	if(operation->phase==DXE_AUTHENTICATE){
		efi_protocol_view view;
		if(efi_protocol_view_get(operation->state->domain,operation->security.handle,&gEfiSecurityArchProtocolGuid,&view)!=EFI_SUCCESS||
			view.interface!=operation->security.interface||view.sequence!=operation->security.sequence)status=EFI_MEDIA_CHANGED;
		if(efi_security_image_policy(operation->state->domain)!=EFI_SUCCESS){
			status=EFI_SECURITY_VIOLATION;
			goto done;
		}
		if(status==EFI_SECURITY_VIOLATION&&driver->image){
			driver->state=EFI_DXE_UNTRUSTED;
			driver->result=status;
			return efi_dxe_dispatch_advance(call,operation);
		}
		if(status==EFI_SUCCESS){
			if(driver->file_type==EFI_FV_FILE_VOLUME_IMAGE){
				uintn_t child=0;
				status=efi_firmware_volume_publish(operation->state->domain,operation->bytes,operation->bytes_size,driver->volume,&child);
				vfree(operation->bytes);
				operation->bytes=NULL;
				if(status==EFI_SUCCESS){
					status=track_child(operation,child);
					if(status!=EFI_SUCCESS){
						(void)efi_firmware_volume_remove(operation->state->domain,child);
						goto done;
					}
					operation->ran=operation->round_ran=true;
					operation->phase=DXE_READ_VOLUME;
					operation->instance++;
					status=efi_dxe_read_section(call,operation,&driver->source,&driver->name,EFI_SECTION_VOLUME_IMAGE);
					if(status!=EFI_SUCCESS&&status!=EFI_NOT_FOUND)goto done;
				}
			}else status=start(call,operation);
		}
	}else if(status==EFI_SUCCESS)status=materialize(call,operation);
	else if(operation->phase==DXE_READ_IMAGE&&status==EFI_NOT_FOUND){
		efi_dxe_drop_pool(operation);
		operation->phase=DXE_READ_TE;
		status=efi_dxe_read_section(call,operation,&driver->source,&driver->name,EFI_SECTION_TE);
	}else if(operation->phase==DXE_READ_VOLUME&&status==EFI_NOT_FOUND&&operation->instance){
		drop_children(operation,false);
		driver->state=EFI_DXE_STARTED;
		driver->result=EFI_SUCCESS;
		return efi_dxe_dispatch_advance(call,operation);
	}
done:
	if(efi_provider_call_pending(call))return status;
	failed(operation,status);
	return efi_dxe_dispatch_advance(call,operation);
}

static const efi_provider_continuation_ops dispatch_ops={.resume=resume,.release=release};

static efi_status dispatch_begin(
	efi_provider_call*call,const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args
){
	(void)service;
	(void)args;
	return efi_dxe_dispatch_begin(call,state);
}

REGISTER_EFI_DXE_SERVICE(dispatch,DISPATCH,EFI_PROVIDER_NO_ARGUMENTS,true,NULL,dispatch_begin);

efi_status efi_dxe_dispatch_begin(efi_provider_call*call,efi_dxe_state*state){
	if(state->dispatching)return EFI_ALREADY_STARTED;
	if(state->scan_complete&&!state->queue&&
		efi_protocol_sequence_get(state->domain)==state->scan_sequence)return EFI_NOT_FOUND;
	dxe_dispatch_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->state=state;
	state->dispatching=true;
	efi_status status=efi_provider_call_bind(call,&dispatch_ops,operation);
	if(status!=EFI_SUCCESS){
		release(state->domain,state,operation);
		return status;
	}
	status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->parameters);
	if(status!=EFI_SUCCESS)return status;
	return efi_dxe_dispatch_scan(call,operation);
}
