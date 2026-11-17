/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"extraction-private.h"

static bool protocol_unchanged(fv_extract_operation*operation,fv_extract_entry*entry){
	efi_protocol_view current;
	return efi_protocol_view_get(operation->state->domain,entry->protocol.handle,&entry->guid,&current)==EFI_SUCCESS&&
		current.interface==entry->protocol.interface&&current.sequence==entry->protocol.sequence;
}

static efi_status volume_live(fv_extract_operation*operation){
	if(!efi_fv_device_live(operation->state,operation->device)||operation->device->snapshot!=operation->snapshot)return EFI_NO_MEDIA;
	if(!(operation->device->attributes&EFI_FV2_READ_STATUS))return EFI_ACCESS_DENIED;
	return EFI_SUCCESS;
}

static void returned_release(fv_extract_operation*operation){
	if(operation->pending&&operation->pending->kind==FV_EXTRACT_GUIDED&&operation->parameters){
		fv_extract_parameters parameters={0};
		if(!mm_copy_from_user(operation->state->domain->mm,&parameters,operation->parameters,sizeof(parameters))&&parameters.buffer)
			(void)efi_domain_consume_pool(operation->state->domain,parameters.buffer,NULL,0);
		((fv_extract_parameters*)mm_phys_to_virt(operation->parameters))->buffer=0;
	}
}

static void buffers_release(fv_extract_operation*operation){
	efi_domain*domain=operation->state->domain;
	returned_release(operation);
	if(operation->input)(void)efi_domain_release_region(domain,operation->input);
	if(operation->destination)(void)efi_domain_free_pool(domain,operation->destination);
	if(operation->scratch)(void)efi_domain_free_pool(domain,operation->scratch);
	operation->input=NULL;
	operation->destination=operation->scratch=0;
}

static void operation_release(efi_domain*domain,void*data,void*context){
	efi_fv_state*state=data;
	fv_extract_operation*operation=context;
	buffers_release(operation);
	if(operation->parameters)(void)efi_domain_free_owned(domain,operation->parameters,1);
	while(operation->entries){
		fv_extract_entry*entry=operation->entries;
		operation->entries=entry->next;
		for(unsigned i=0;i<entry->producer_count;i++)efi_image_call_put(entry->producers[i]);
		state->decoded_bytes-=entry->charge;
		vfree(entry->bytes);
		free(entry);
	}
	efi_fv_snapshot_put(operation->snapshot);
	state->active_extractions--;
	free(operation);
}

static efi_status cache_request(
	fv_extract_operation*operation,fv_extract_kind kind,const efi_guid*guid,const void*source,size_t size,size_t expected,
	void**output,size_t*length,uint32_t*authentication
){
	for(fv_extract_entry*entry=operation->entries;entry;entry=entry->next){
		if(entry->kind!=kind||entry->source!=source||entry->source_size!=size)continue;
		if(entry->phase!=FV_EXTRACT_READY||!protocol_unchanged(operation,entry))return EFI_MEDIA_CHANGED;
		*output=entry->bytes;
		*length=entry->size;
		if(authentication)*authentication=entry->authentication;
		return EFI_SUCCESS;
	}
	efi_protocol_view protocol;
	efi_status status=efi_protocol_view_first(operation->state->domain,guid,&protocol);
	if(status!=EFI_SUCCESS){
		if(status==EFI_NOT_FOUND&&kind==FV_EXTRACT_STANDARD)return EFI_UNSUPPORTED;
		return status;
	}
	if(!protocol.interface)return EFI_PROTOCOL_ERROR;
	if(operation->count>=EFI_FV_EXTRACT_CACHE_LIMIT)return EFI_OUT_OF_RESOURCES;
	fv_extract_entry*entry=zalloc(sizeof(*entry));
	if(!entry)return EFI_OUT_OF_RESOURCES;
	entry->kind=kind;
	entry->source=source;
	entry->source_size=size;
	entry->expected=expected;
	entry->guid=*guid;
	entry->protocol=protocol;
	entry->next=operation->entries;
	operation->entries=entry;
	operation->count++;
	operation->pending=entry;
	return EFI_NOT_READY;
}

static efi_status standard(void*context,const void*data,size_t size,size_t expected,void**output,size_t*length){
	return cache_request(context,FV_EXTRACT_STANDARD,&gEfiDecompressProtocolGuid,data,size,expected,output,length,NULL);
}

static efi_status guided(
	void*context,const efi_guid*guid,const void*data,size_t size,void**output,size_t*length,uint32_t*authentication
){
	return cache_request(context,FV_EXTRACT_GUIDED,guid,data,size,0,output,length,authentication);
}

static void borrowed_release(void*context,void*data){
	(void)context;
	(void)data;
}

static const efi_fv_extract_ops extractors={.decompress=standard,.guided=guided,.release=borrowed_release};

static efi_status invoke(efi_provider_call*call,fv_extract_operation*operation){
	fv_extract_entry*entry=operation->pending;
	efi_domain*domain=operation->state->domain;
	if(!protocol_unchanged(operation,entry))return EFI_MEDIA_CHANGED;
	uintn_t function=0,interface=entry->protocol.interface;
	size_t offset=entry->phase==FV_EXTRACT_DECOMPRESS?offsetof(efi_decompress_protocol,decompress):0;
	if(interface>UINTN_MAX-offset||mm_copy_from_user(domain->mm,&function,interface+offset,sizeof(function))||
		!efi_guest_address_valid(domain->mm,function))return EFI_INVALID_PARAMETER;
	uintn_t input=mm_pinned_phys(operation->input->memory),parameters=operation->parameters;
	uintn_t args[7]={interface,input,entry->source_size,0,0,0,0};
	unsigned count=5;
	if(entry->phase==FV_EXTRACT_GET_INFO){
		args[3]=parameters+offsetof(fv_extract_parameters,destination_size);
		args[4]=parameters+offsetof(fv_extract_parameters,scratch_size);
	}else if(entry->phase==FV_EXTRACT_DECOMPRESS){
		args[3]=operation->destination;
		args[4]=operation->destination_size;
		args[5]=operation->scratch;
		args[6]=operation->scratch_size;
		count=7;
	}else{
		args[2]=parameters+offsetof(fv_extract_parameters,buffer);
		args[3]=parameters+offsetof(fv_extract_parameters,size);
		args[4]=parameters+offsetof(fv_extract_parameters,authentication);
	}
	if(entry->producer_count>=ARRAY_SIZE(entry->producers))return EFI_PROTOCOL_ERROR;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	efi_image_record*pin=efi_image_callback_pin(record);
	efi_status status=EFI_ACCESS_DENIED;
	if(pin){
		entry->producers[entry->producer_count++]=pin;
		status=efi_provider_call_upcall(call,record,function,args,count);
	}
	efi_image_unref(record);
	return status;
}

static efi_status start_pending(efi_provider_call*call,fv_extract_operation*operation){
	fv_extract_entry*entry=operation->pending;
	efi_domain*domain=operation->state->domain;
	efi_status status=EFI_SUCCESS;
	if(!operation->parameters)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->parameters);
	if(status!=EFI_SUCCESS)return status;
	memzero((void*)mm_phys_to_virt(operation->parameters),sizeof(fv_extract_parameters));
	status=efi_domain_allocate_region(domain,efi_bs_data,MAX(entry->source_size,1),VM_READ,&operation->input);
	if(status!=EFI_SUCCESS)return status;
	memcpy(mm_pinned_data(operation->input->memory),entry->source,entry->source_size);
	entry->phase=entry->kind==FV_EXTRACT_STANDARD?FV_EXTRACT_GET_INFO:FV_EXTRACT_GUID;
	return invoke(call,operation);
}

static efi_status progress(efi_provider_call*call,fv_extract_operation*operation){
	efi_status status=volume_live(operation);
	if(status!=EFI_SUCCESS)return status;
	operation->pending=NULL;
	efi_fv_section section={0};
	status=efi_fv_section_find(
		&operation->snapshot->view,operation->file,operation->type,operation->instance,&extractors,operation,&section
	);
	if(status==EFI_SUCCESS)status=efi_fv_read_emit(
		operation->state->domain,&operation->output,section.data,section.size,section.authentication,NULL,NULL
	);
	efi_fv_section_free(&section);
	if(status==EFI_NOT_READY&&operation->pending)return start_pending(call,operation);
	return status;
}

static efi_status reserve(fv_extract_operation*operation,fv_extract_entry*entry,size_t size){
	if(size>EFI_FV_BYTES_LIMIT-operation->state->decoded_bytes)return EFI_OUT_OF_RESOURCES;
	entry->charge=size;
	operation->state->decoded_bytes+=size;
	return EFI_SUCCESS;
}

static efi_status prepare_destination(efi_provider_call*call,fv_extract_operation*operation,const fv_extract_parameters*parameters){
	fv_extract_entry*entry=operation->pending;
	if(parameters->destination_size!=entry->expected)return EFI_VOLUME_CORRUPTED;
	if(parameters->scratch_size>EFI_FV_EXTRACT_SCRATCH_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_status status=reserve(operation,entry,parameters->destination_size);
	if(status!=EFI_SUCCESS)return status;
	operation->destination_size=parameters->destination_size;
	operation->scratch_size=parameters->scratch_size;
	efi_domain*domain=operation->state->domain;
	status=efi_domain_allocate_pool(domain,efi_bs_data,MAX(operation->destination_size,1),&operation->destination);
	if(status==EFI_SUCCESS&&operation->scratch_size)
		status=efi_domain_allocate_pool(domain,efi_bs_data,operation->scratch_size,&operation->scratch);
	if(status!=EFI_SUCCESS)return status;
	entry->phase=FV_EXTRACT_DECOMPRESS;
	return invoke(call,operation);
}

static efi_status accept(fv_extract_operation*operation,const fv_extract_parameters*parameters){
	fv_extract_entry*entry=operation->pending;
	efi_domain*domain=operation->state->domain;
	bool standard=entry->kind==FV_EXTRACT_STANDARD;
	uintn_t pool=standard?operation->destination:parameters->buffer;
	size_t size=standard?operation->destination_size:parameters->size,extent=0;
	if(efi_domain_pool_extent(domain,pool,&extent)!=EFI_SUCCESS||size>extent)return EFI_INVALID_PARAMETER;
	if(!standard){
		uint32_t authentication=parameters->authentication;
		if(authentication&~(EFI_AUTH_STATUS_ALL|EFI_AUTH_STATUS_LOCAL_MASK)||
			(authentication&EFI_AUTH_STATUS_ALL)!=(authentication>>EFI_AUTH_STATUS_LOCAL_SHIFT))return EFI_PROTOCOL_ERROR;
		efi_status status=reserve(operation,entry,size);
		if(status!=EFI_SUCCESS)return status;
	}
	void*bytes=vmalloc(MAX(size,1));
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_consume_pool(domain,pool,bytes,size);
	if(status!=EFI_SUCCESS){
		vfree(bytes);
		return status;
	}
	if(standard)operation->destination=0;
	else ((fv_extract_parameters*)mm_phys_to_virt(operation->parameters))->buffer=0;
	entry->bytes=bytes;
	entry->size=size;
	entry->authentication=standard?0:parameters->authentication;
	entry->phase=FV_EXTRACT_READY;
	buffers_release(operation);
	return EFI_SUCCESS;
}

static efi_status resume(efi_provider_call*call,void*data,void*context,efi_status status){
	(void)data;
	fv_extract_operation*operation=context;
	if(status!=EFI_SUCCESS)return status;
	status=volume_live(operation);
	if(status!=EFI_SUCCESS)return status;
	if(!protocol_unchanged(operation,operation->pending))return EFI_MEDIA_CHANGED;
	fv_extract_parameters parameters;
	if(mm_copy_from_user(operation->state->domain->mm,&parameters,operation->parameters,sizeof(parameters)))return EFI_INVALID_PARAMETER;
	if(operation->pending->phase==FV_EXTRACT_GET_INFO)return prepare_destination(call,operation,&parameters);
	status=accept(operation,&parameters);
	if(status!=EFI_SUCCESS)return status;
	return progress(call,operation);
}

static const efi_provider_continuation_ops operation_ops={.resume=resume,.release=operation_release};

efi_status efi_fv_extract_begin(efi_provider_call*call,efi_fv_state*state,efi_fv_device*device,const uint64_t*args){
	if(!(device->attributes&EFI_FV2_READ_STATUS))return EFI_ACCESS_DENIED;
	if(args[2]>UINT8_MAX)return EFI_INVALID_PARAMETER;
	efi_fv_read_output output;
	efi_status status=efi_fv_read_prepare(state->domain,args,EFI_FV_READ_SECTION,&output);
	if(status!=EFI_SUCCESS)return status;
	efi_guid name;
	if(mm_copy_from_user(state->domain->mm,&name,args[1],sizeof(name)))return EFI_INVALID_PARAMETER;
	const efi_fv_file*file=efi_fv_file_find(&device->snapshot->view,&name);
	if(!file)return EFI_NOT_FOUND;
	if(state->active_extractions>=EFI_FV_EXTRACT_ACTIVE_LIMIT)return EFI_OUT_OF_RESOURCES;
	fv_extract_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->state=state;
	operation->device=device;
	operation->snapshot=efi_fv_snapshot_ref(device->snapshot);
	operation->file=file;
	operation->output=output;
	operation->type=(efi_section_type)args[2];
	operation->instance=args[3];
	state->active_extractions++;
	status=efi_provider_call_bind(call,&operation_ops,operation);
	if(status!=EFI_SUCCESS){
		operation_release(state->domain,state,operation);
		return status;
	}
	return progress(call,operation);
}
