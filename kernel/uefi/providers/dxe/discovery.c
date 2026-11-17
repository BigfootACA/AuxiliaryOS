/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dispatch-private.h"

extern const efi_guid gAprioriGuid;

bool efi_dxe_volume_unchanged(efi_dxe_state*state,const efi_protocol_view*view){
	efi_protocol_view current;
	return efi_protocol_view_get(state->domain,view->handle,&gEfiFirmwareVolume2ProtocolGuid,&current)==EFI_SUCCESS&&
		current.interface==view->interface&&current.sequence==view->sequence;
}

efi_status efi_dxe_dispatch_call(
	efi_provider_call*call,dxe_dispatch_operation*operation,uintn_t function,const uintn_t*args,unsigned count
){
	efi_domain*domain=operation->state->domain;
	if(!efi_guest_address_valid(domain->mm,function))return EFI_INVALID_PARAMETER;
	efi_image_call_put(operation->producer);
	operation->producer=NULL;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	operation->producer=efi_image_callback_pin(record);
	efi_status status=EFI_ACCESS_DENIED;
	if(operation->producer)status=efi_provider_call_upcall(call,record,function,args,count);
	efi_image_unref(record);
	return status;
}

efi_status efi_dxe_read_section(
	efi_provider_call*call,dxe_dispatch_operation*operation,const efi_protocol_view*view,const efi_guid*name,efi_section_type type
){
	efi_domain*domain=operation->state->domain;
	if(!efi_dxe_volume_unchanged(operation->state,view))return EFI_MEDIA_CHANGED;
	uintn_t function=0;
	size_t offset=offsetof(efi_firmware_volume2_protocol,read_section);
	if(view->interface>UINTN_MAX-offset||mm_copy_from_user(domain->mm,&function,view->interface+offset,sizeof(function)))return EFI_INVALID_PARAMETER;
	dxe_dispatch_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	parameters->name=*name;
	parameters->buffer=parameters->size=parameters->authentication=0;
	uintn_t base=operation->parameters;
	uintn_t args[]={
		view->interface,base+offsetof(dxe_dispatch_parameters,name),type,operation->instance,
		base+offsetof(dxe_dispatch_parameters,buffer),base+offsetof(dxe_dispatch_parameters,size),
		base+offsetof(dxe_dispatch_parameters,authentication),
	};
	return efi_dxe_dispatch_call(call,operation,function,args,ARRAY_SIZE(args));
}

efi_status efi_dxe_take_pool(dxe_dispatch_operation*operation,void**bytes,size_t*size,uint32_t*authentication){
	dxe_dispatch_parameters parameters;
	efi_domain*domain=operation->state->domain;
	if(mm_copy_from_user(domain->mm,&parameters,operation->parameters,sizeof(parameters)))return EFI_INVALID_PARAMETER;
	size_t extent=0;
	if(parameters.size>EFI_FV_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(efi_domain_pool_extent(domain,parameters.buffer,&extent)!=EFI_SUCCESS||parameters.size>extent)return EFI_INVALID_PARAMETER;
	void*copy=vmalloc(MAX(parameters.size,1));
	if(!copy)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_consume_pool(domain,parameters.buffer,copy,parameters.size);
	if(status!=EFI_SUCCESS){
		vfree(copy);
		return status;
	}
	((dxe_dispatch_parameters*)mm_phys_to_virt(operation->parameters))->buffer=0;
	*bytes=copy;
	*size=parameters.size;
	*authentication=parameters.authentication;
	return EFI_SUCCESS;
}

void efi_dxe_drop_pool(dxe_dispatch_operation*operation){
	if(!operation->parameters)return;
	dxe_dispatch_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	if(parameters->buffer)(void)efi_domain_consume_pool(operation->state->domain,parameters->buffer,NULL,0);
	parameters->buffer=0;
}

static efi_status next_file(efi_provider_call*call,dxe_dispatch_operation*operation){
	if(++operation->scanned>EFI_DXE_SCAN_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_protocol_view*view=operation->volumes+operation->cursor;
	if(!efi_dxe_volume_unchanged(operation->state,view))return EFI_MEDIA_CHANGED;
	efi_firmware_volume2_protocol protocol;
	if(mm_copy_from_user(operation->state->domain->mm,&protocol,view->interface,sizeof(protocol))||
		!protocol.key_size||protocol.key_size>EFI_DXE_KEY_LIMIT)return EFI_PROTOCOL_ERROR;
	dxe_dispatch_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	parameters->type=EFI_FV_FILE_ALL;
	uintn_t base=operation->parameters;
	uintn_t args[]={
		view->interface,base+offsetof(dxe_dispatch_parameters,key),base+offsetof(dxe_dispatch_parameters,type),
		base+offsetof(dxe_dispatch_parameters,name),base+offsetof(dxe_dispatch_parameters,attributes),
		base+offsetof(dxe_dispatch_parameters,size),
	};
	operation->phase=DXE_SCAN_NEXT;
	return efi_dxe_dispatch_call(call,operation,(uintn_t)protocol.next_file,args,ARRAY_SIZE(args));
}

static efi_status next_volume(efi_provider_call*call,dxe_dispatch_operation*operation){
	vfree(operation->apriori);
	operation->apriori=NULL;
	operation->apriori_count=0;
	if(operation->cursor>=operation->count)return efi_dxe_dispatch_advance(call,operation);
	operation->scanned=0;
	operation->instance=0;
	operation->phase=DXE_SCAN_APRIORI;
	return efi_dxe_read_section(call,operation,operation->volumes+operation->cursor,&gAprioriGuid,EFI_SECTION_RAW);
}

efi_status efi_dxe_dispatch_scan(efi_provider_call*call,dxe_dispatch_operation*operation){
	if(++operation->rounds>EFI_DXE_DRIVER_LIMIT)return EFI_OUT_OF_RESOURCES;
	operation->state->scan_complete=false;
	free(operation->volumes);
	operation->volumes=NULL;
	operation->count=operation->cursor=0;
	operation->scan_sequence=efi_protocol_sequence_get(operation->state->domain);
	size_t count=0;
	efi_status status=efi_protocol_views(operation->state->domain,&gEfiFirmwareVolume2ProtocolGuid,NULL,0,&count);
	if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)return status;
	if(count>EFI_DXE_VOLUME_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(count){
		operation->volumes=malloc(count*sizeof(*operation->volumes));
		if(!operation->volumes)return EFI_OUT_OF_RESOURCES;
		status=efi_protocol_views(operation->state->domain,&gEfiFirmwareVolume2ProtocolGuid,operation->volumes,count,&operation->count);
		if(status!=EFI_SUCCESS)return status;
	}
	operation->round_ran=false;
	return next_volume(call,operation);
}

static efi_dxe_driver*discover(dxe_dispatch_operation*operation,const dxe_dispatch_parameters*parameters){
	efi_dxe_state*state=operation->state;
	efi_protocol_view*view=operation->volumes+operation->cursor;
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->source.handle==view->handle&&driver->source.interface==view->interface&&driver->source.sequence==view->sequence&&
			!memcmp(&driver->name,&parameters->name,sizeof(parameters->name)))return driver;
	}
	if(state->driver_count>=EFI_DXE_DRIVER_LIMIT)return NULL;
	efi_dxe_driver*driver=zalloc(sizeof(*driver));
	if(!driver)return NULL;
	driver->volume=view->handle;
	driver->source=*view;
	driver->name=parameters->name;
	driver->file_type=parameters->type;
	for(size_t i=0;i<operation->apriori_count;i++)if(!memcmp(operation->apriori+i,&driver->name,sizeof(driver->name))){
		driver->priority=i+1;
		break;
	}
	if(list_obj_add(&state->drivers,&driver->node)){
		free(driver);
		return NULL;
	}
	state->driver_count++;
	return driver;
}

efi_status efi_dxe_scan_resume(efi_provider_call*call,dxe_dispatch_operation*operation,efi_status status){
	efi_dxe_state*state=operation->state;
	if(!efi_dxe_volume_unchanged(state,operation->volumes+operation->cursor)){
		efi_dxe_drop_pool(operation);
		operation->cursor++;
		return next_volume(call,operation);
	}
	if(operation->phase==DXE_SCAN_APRIORI){
		if(status==EFI_SUCCESS){
			void*bytes=NULL;
			size_t size=0;
			uint32_t authentication=0;
			status=efi_dxe_take_pool(operation,&bytes,&size,&authentication);
			if(status!=EFI_SUCCESS)return status;
			if(size%sizeof(efi_guid)||size/sizeof(efi_guid)>EFI_DXE_DRIVER_LIMIT){
				vfree(bytes);
				return EFI_VOLUME_CORRUPTED;
			}
			operation->apriori=bytes;
			operation->apriori_count=size/sizeof(efi_guid);
		}else{
			efi_dxe_drop_pool(operation);
			if(status!=EFI_NOT_FOUND&&status!=EFI_UNSUPPORTED)return status;
		}
		memzero((void*)mm_phys_to_virt(operation->parameters),sizeof(dxe_dispatch_parameters));
		return next_file(call,operation);
	}
	if(operation->phase==DXE_SCAN_DEPENDENCY){
		efi_dxe_driver*driver=operation->driver;
		if(status!=EFI_SUCCESS)efi_dxe_drop_pool(operation);
		if(status==EFI_NOT_FOUND){
			driver->no_dependency=true;
			driver->state=EFI_DXE_WAITING;
		}else if(status==EFI_SUCCESS){
			void*bytes=NULL;
			size_t size=0;
			uint32_t authentication=0;
			status=efi_dxe_take_pool(operation,&bytes,&size,&authentication);
			if(status==EFI_SUCCESS)status=efi_dxe_dependency_create(bytes,size,&driver->dependency);
			vfree(bytes);
			driver->authentication=authentication;
			driver->state=status==EFI_SUCCESS?EFI_DXE_WAITING:EFI_DXE_FAILED;
			driver->result=status;
		}else if(status!=EFI_PROTOCOL_ERROR&&status!=EFI_NOT_READY&&status!=EFI_UNSUPPORTED){
			driver->state=EFI_DXE_FAILED;
			driver->result=status;
		}
		efi_dxe_drop_pool(operation);
		operation->driver=NULL;
		return next_file(call,operation);
	}
	if(status==EFI_NOT_FOUND){
		operation->cursor++;
		return next_volume(call,operation);
	}
	if(status!=EFI_SUCCESS)return status;
	dxe_dispatch_parameters parameters;
	if(mm_copy_from_user(state->domain->mm,&parameters,operation->parameters,sizeof(parameters)))return EFI_INVALID_PARAMETER;
	if(parameters.type!=EFI_FV_FILE_DRIVER&&parameters.type!=EFI_FV_FILE_COMBINED_PEIM_DRIVER&&parameters.type!=EFI_FV_FILE_VOLUME_IMAGE)
		return next_file(call,operation);
	efi_dxe_driver*driver=discover(operation,&parameters);
	if(!driver)return EFI_OUT_OF_RESOURCES;
	if(driver->state!=EFI_DXE_DISCOVERED)return next_file(call,operation);
	operation->driver=driver;
	operation->phase=DXE_SCAN_DEPENDENCY;
	return efi_dxe_read_section(call,operation,&driver->source,&driver->name,EFI_SECTION_DXE_DEPEX);
}
