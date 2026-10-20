/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"volume-private.h"
#include<kernel/mm/memory.h>

efi_fv_device*efi_fv_device_find(efi_fv_state*state,uintn_t backing){
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(device,l,efi_fv_device,node);
		if(device->backing==backing)return device;
	}
	return NULL;
}

bool efi_fv_device_live(efi_fv_state*state,const efi_fv_device*device){
	uintn_t interface=0;
	return device&&device->present&&
		efi_protocol_lookup(state->domain,device->backing,&gEfiFirmwareVolume2ProtocolGuid,&interface)==EFI_SUCCESS&&
		interface==device->backing;
}

static void bindings(const efi_fv_device*device,efi_protocol_binding*pairs){
	pairs[0]=(efi_protocol_binding){gEfiFirmwareVolume2ProtocolGuid,device->backing};
	pairs[1]=(efi_protocol_binding){gEfiDevicePathProtocolGuid,device->backing+EFI_FV_PATH_OFFSET};
}

efi_fv_snapshot*efi_fv_snapshot_ref(efi_fv_snapshot*snapshot){
	if(snapshot)snapshot->references++;
	return snapshot;
}

void efi_fv_snapshot_put(efi_fv_snapshot*snapshot){
	if(!snapshot||--snapshot->references)return;
	snapshot->owner->bytes-=snapshot->charged;
	efi_fv_view_free(&snapshot->view);
	free(snapshot);
}

static void release_contents(efi_fv_state*state,efi_fv_device*device){
	if(device->memory)(void)efi_domain_release_region(state->domain,device->memory);
	device->memory=NULL;
	efi_fv_snapshot_put(device->snapshot);
	device->snapshot=NULL;
}

static void destroy(efi_domain*domain,void*data){
	efi_fv_state*state=data;
	while(state->volumes){
		container_val(device,list_first(state->volumes),efi_fv_device,node);
		list_obj_strip(&state->volumes,&device->node);
		if(device->present)efi_protocol_remove_handle(domain,device->backing);
		release_contents(state,device);
		if(device->backing)(void)efi_domain_free_owned(domain,device->backing,1);
		free(device);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_fv_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	*data=state;
	return 0;
}

static efi_status attributes(efi_fv_state*state,efi_fv_device*device,efi_fv_method method,uintn_t address){
	efi_domain*domain=state->domain;
	uint32_t permissions=VM_WRITE|(method==EFI_FV_SET_ATTRIBUTES?VM_READ:0);
	if(!efi_provider_user_range(domain->mm,address,sizeof(uint64_t),permissions))return EFI_INVALID_PARAMETER;
	uint64_t value=device->attributes;
	if(method==EFI_FV_SET_ATTRIBUTES){
		uint64_t requested=0;
		if(mm_copy_from_user(domain->mm,&requested,address,sizeof(requested)))return EFI_INVALID_PARAMETER;
		if(value&EFI_FV2_LOCK_STATUS)return EFI_ACCESS_DENIED;
		if(requested&EFI_FV2_WRITE_STATUS)return EFI_INVALID_PARAMETER;
		uint64_t mask=EFI_FV2_READ_STATUS|EFI_FV2_LOCK_STATUS;
		value=(value&~mask)|(requested&mask);
	}
	if(mm_copy_to_user(domain->mm,address,&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	device->attributes=value;
	return EFI_SUCCESS;
}

static unsigned argument_count(unsigned method){
	switch(method){
		case EFI_FV_GET_ATTRIBUTES:case EFI_FV_SET_ATTRIBUTES:return 2;
		case EFI_FV_READ_FILE:case EFI_FV_READ_SECTION:return 7;
		case EFI_FV_NEXT_FILE:return 6;
		case EFI_FV_WRITE_FILE:case EFI_FV_GET_INFO:case EFI_FV_SET_INFO:return 4;
		default:return 0;
	}
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_fv_state*state=data;
	if(method>=EFI_FV_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(args[0]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_fv_device*device=efi_fv_device_find(state,args[0]);
	if(!device)return EFI_INVALID_PARAMETER;
	if(!efi_fv_device_live(state,device))return EFI_NO_MEDIA;
	switch((efi_fv_method)method){
		case EFI_FV_GET_ATTRIBUTES:case EFI_FV_SET_ATTRIBUTES:
			if(args[1]>UINTN_MAX)return EFI_INVALID_PARAMETER;
			return attributes(state,device,(efi_fv_method)method,args[1]);
		case EFI_FV_READ_FILE:case EFI_FV_READ_SECTION:
			return efi_fv_provider_read(state,device,(efi_fv_method)method,args);
		case EFI_FV_NEXT_FILE:return efi_fv_provider_next(state,device,args);
		case EFI_FV_WRITE_FILE:
			if(!args[1]||args[1]>UINT32_MAX||args[2]>EFI_FV_RELIABLE_WRITE)return EFI_INVALID_PARAMETER;
			return EFI_WRITE_PROTECTED;
		case EFI_FV_GET_INFO:case EFI_FV_SET_INFO:{
			efi_guid type;
			if(args[1]>UINTN_MAX||mm_copy_from_user(domain->mm,&type,args[1],sizeof(type)))return EFI_INVALID_PARAMETER;
			return EFI_UNSUPPORTED;
		}
		default:return EFI_UNSUPPORTED;
	}
}

static efi_status begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	if(method!=EFI_FV_READ_SECTION)return invoke(domain,data,method,args);
	efi_fv_state*state=data;
	if(args[0]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_fv_device*device=efi_fv_device_find(state,args[0]);
	if(!device)return EFI_INVALID_PARAMETER;
	if(!efi_fv_device_live(state,device))return EFI_NO_MEDIA;
	return efi_fv_extract_begin(call,state,device,args);
}

static const efi_provider_ops firmware_volume_provider={
	.type=EFI_PROVIDER_FIRMWARE_VOLUME,
	.dependencies=EFI_PROVIDER_DEPEND_DECOMPRESS,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
	.begin=begin,
};

REGISTER_EFI_PROVIDER(firmware_volume_provider);

static efi_status prepare_interface(efi_fv_state*state,efi_fv_device*device){
	efi_domain*domain=state->domain;
	const efi_fv_view*view=&device->snapshot->view;
	efi_status status=EFI_SUCCESS;
	if(!state->stubs)status=efi_provider_stubs_create(domain,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&device->backing);
	if(status!=EFI_SUCCESS)return status;
	const efi_firmware_volume2_protocol protocol={
		.get_attributes=(efi_fv_get_attributes)(state->stubs+EFI_FV_GET_ATTRIBUTES*EFI_PROVIDER_STUB_SIZE),
		.set_attributes=(efi_fv_set_attributes)(state->stubs+EFI_FV_SET_ATTRIBUTES*EFI_PROVIDER_STUB_SIZE),
		.read_file=(efi_fv_read_file)(state->stubs+EFI_FV_READ_FILE*EFI_PROVIDER_STUB_SIZE),
		.read_section=(efi_fv_read_section)(state->stubs+EFI_FV_READ_SECTION*EFI_PROVIDER_STUB_SIZE),
		.write_file=(efi_fv_write_file)(state->stubs+EFI_FV_WRITE_FILE*EFI_PROVIDER_STUB_SIZE),
		.next_file=(efi_fv_next_file)(state->stubs+EFI_FV_NEXT_FILE*EFI_PROVIDER_STUB_SIZE),
		.key_size=sizeof(efi_fv_cursor),
		.parent=(efi_handle)device->parent,
		.get_info=(efi_fv_get_info)(state->stubs+EFI_FV_GET_INFO*EFI_PROVIDER_STUB_SIZE),
		.set_info=(efi_fv_set_info)(state->stubs+EFI_FV_SET_INFO*EFI_PROVIDER_STUB_SIZE),
	};
	uintn_t source=mm_pinned_phys(device->memory->memory);
	memmap_device_path memory={
		.header={HARDWARE_DEVICE_PATH,HW_MEMMAP_DP,sizeof(memory)},
		.type=efi_bs_data,
		.starting={.uintn=source},
		.ending={.uintn=source+view->size-1},
	};
	media_fw_vol_device_path volume={
		.header={MEDIA_DEVICE_PATH,MEDIA_PIWG_FW_VOL_DP,sizeof(volume)},
		.fv_name=view->name,
	};
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	uintn_t path=device->backing+EFI_FV_PATH_OFFSET;
	if(mm_copy_to_user(domain->mm,device->backing,&protocol,sizeof(protocol))||
		mm_copy_to_user(domain->mm,path,&memory,sizeof(memory)))return EFI_INVALID_PARAMETER;
	path+=sizeof(memory);
	if(view->named){
		if(mm_copy_to_user(domain->mm,path,&volume,sizeof(volume)))return EFI_INVALID_PARAMETER;
		path+=sizeof(volume);
	}
	if(mm_copy_to_user(domain->mm,path,&end,sizeof(end)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

efi_status efi_firmware_volume_publish(efi_domain*domain,const void*bytes,size_t size,uintn_t parent,uintn_t*handle){
	if(!domain||!bytes||!handle)return EFI_INVALID_PARAMETER;
	if(size>EFI_FV_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_provider_instance*instance=efi_provider_call_get(domain,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return EFI_NOT_READY;
	efi_fv_state*state=instance->state;
	efi_fv_device*device=NULL;
	efi_status status=EFI_OUT_OF_RESOURCES;
	bool linked=false;
	if(state->count>=EFI_FV_VOLUME_LIMIT||size>EFI_FV_BYTES_LIMIT-state->bytes)goto done;
	uintn_t parent_interface=0;
	if(parent&&efi_protocol_lookup(domain,parent,&gEfiFirmwareVolume2ProtocolGuid,&parent_interface)!=EFI_SUCCESS){
		status=EFI_NOT_FOUND;
		goto done;
	}
	if(!(device=zalloc(sizeof(*device))))goto done;
	if(!(device->snapshot=zalloc(sizeof(*device->snapshot))))goto done;
	device->snapshot->owner=state;
	device->snapshot->references=1;
	efi_fv_view*view=&device->snapshot->view;
	status=efi_fv_view_create(bytes,size,view);
	if(status!=EFI_SUCCESS)goto done;
	device->snapshot->charged=size;
	state->bytes+=size;
	device->parent=parent;
	status=efi_domain_allocate_region(domain,efi_bs_data,view->size,VM_READ,&device->memory);
	if(status!=EFI_SUCCESS)goto done;
	uintn_t source=mm_pinned_phys(device->memory->memory);
	memcpy((void*)mm_phys_to_virt(source),view->bytes,view->size);
	unsigned alignment=MIN((unsigned)((view->attributes&EFI_FVB_ALIGNMENT)>>16),(unsigned)__builtin_ctzll(source));
	device->attributes=EFI_FV2_READ_DISABLE_CAP|EFI_FV2_READ_ENABLE_CAP|EFI_FV2_READ_STATUS|
		EFI_FV2_WRITE_DISABLE_CAP|EFI_FV2_LOCK_CAP|((uint64_t)alignment<<16);
	status=prepare_interface(state,device);
	if(status!=EFI_SUCCESS)goto done;
	if(list_obj_add(&state->volumes,&device->node)){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	linked=true;
	efi_protocol_binding pairs[2];
	bindings(device,pairs);
	uintn_t published=device->backing;
	status=efi_protocol_install_many(domain,&published,pairs,ARRAY_SIZE(pairs),false,true,NULL,NULL);
	if(status!=EFI_SUCCESS)goto done;
	device->present=true;
	state->count++;
	*handle=device->backing;
	device=NULL;
done:
	if(device){
		if(linked)list_obj_strip(&state->volumes,&device->node);
		release_contents(state,device);
		if(device->backing)(void)efi_domain_free_owned(domain,device->backing,1);
		free(device);
	}
	if(status!=EFI_SUCCESS&&!state->count&&state->stubs){
		(void)efi_domain_free_owned(domain,state->stubs,1);
		state->stubs=0;
	}
	efi_provider_call_put(domain,instance);
	return status;
}

efi_status efi_firmware_volume_remove(efi_domain*domain,uintn_t handle){
	if(!domain||!handle)return EFI_INVALID_PARAMETER;
	efi_provider_instance*instance=efi_provider_call_get(domain,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return EFI_NOT_READY;
	efi_fv_state*state=instance->state;
	efi_fv_device*device=efi_fv_device_find(state,handle);
	efi_status status=EFI_NOT_FOUND;
	if(!device||!device->present)goto done;
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(child,l,efi_fv_device,node);
		if(child->present&&child->parent==handle){
			status=EFI_ACCESS_DENIED;
			goto done;
		}
	}
	efi_protocol_binding pairs[2];
	bindings(device,pairs);
	status=efi_protocol_uninstall_many(domain,handle,pairs,ARRAY_SIZE(pairs));
	if(status==EFI_SUCCESS){
		device->present=false;
		release_contents(state,device);
	}
done:
	efi_provider_call_put(domain,instance);
	return status;
}
