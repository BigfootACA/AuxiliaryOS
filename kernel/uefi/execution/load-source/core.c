/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"source-private.h"
#include"../../providers/provider-private.h"

void efi_image_source_release(void*data){
	efi_image_source_operation*operation=data;
	if(!operation)return;
	if(operation->buffer)(void)efi_domain_release_region(operation->domain,operation->buffer);
	if(operation->information)(void)efi_domain_release_region(operation->domain,operation->information);
	if(operation->parameters)(void)efi_domain_free_owned(operation->domain,operation->parameters,1);
	if(operation->argument_path)(void)efi_domain_free_owned(operation->domain,operation->argument_path,operation->path_pages);
	if(operation->filename)(void)efi_domain_free_owned(operation->domain,operation->filename,operation->filename_pages);
	efi_image_call_put(operation->provider);
	efi_image_unref(operation->parent);
	free(operation->path);
	efi_domain*domain=operation->domain;
	free(operation);
	efi_domain_unref(domain);
}

efi_status efi_image_source_region(efi_image_source_operation*operation,efi_memory_region**region,size_t size){
	if(*region){
		if(size<=mm_pinned_size((*region)->memory))return EFI_SUCCESS;
		efi_status status=efi_domain_release_region(operation->domain,*region);
		if(status!=EFI_SUCCESS)return status;
		*region=NULL;
	}
	return efi_domain_allocate_region(operation->domain,efi_loader_data,size,VM_READ|VM_WRITE,region);
}

static efi_status select_protocol(efi_image_source_operation*operation,const efi_guid*guid,efi_image_source_kind kind){
	uintn_t handle=0;
	size_t matched=0;
	efi_status status=efi_protocol_locate_path(operation->domain,guid,operation->path,operation->path_size,&handle,&matched);
	if(status!=EFI_SUCCESS)return status;
	status=efi_protocol_view_get(operation->domain,handle,guid,&operation->source);
	if(status!=EFI_SUCCESS)return status;
	if(!operation->source.interface)return EFI_UNSUPPORTED;
	operation->protocol=*guid;
	operation->kind=kind;
	operation->matched=matched;
	return EFI_SUCCESS;
}

static bool unchanged(efi_image_source_operation*operation){
	efi_protocol_view current;
	if(efi_protocol_view_get(operation->domain,operation->source.handle,&operation->protocol,&current)!=EFI_SUCCESS||
		current.interface!=operation->source.interface||current.sequence!=operation->source.sequence)return false;
	if(operation->kind==EFI_IMAGE_SOURCE_FIRMWARE_VOLUME){
		uintn_t handle=0;
		size_t matched=0;
		if(efi_protocol_locate_path(operation->domain,&operation->protocol,operation->path,operation->path_size,&handle,&matched)!=EFI_SUCCESS||
			handle!=current.handle||matched!=operation->matched)return false;
		uintn_t interface=0;
		void*path=NULL;
		size_t size=0;
		if(efi_protocol_lookup(operation->domain,current.handle,&gEfiDevicePathProtocolGuid,&interface)!=EFI_SUCCESS||
			efi_protocol_read_path(operation->domain,interface,&path,&size)!=EFI_SUCCESS)return false;
		/* LocateDevicePath intentionally uses the registry's saved namespace.
		 * A writable interface may have changed without a reinstall callback. */
		bool matches=size==matched+sizeof(efi_device_path_protocol)&&!memcmp(path,operation->path,matched);
		free(path);
		if(!matches)return false;
	}
	return true;
}

efi_status efi_image_source_call(
	efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,
	uintn_t function,const uintn_t*args,unsigned count
){
	if(!operation->closing&&!unchanged(operation))return EFI_MEDIA_CHANGED;
	efi_image_record*record=efi_image_code_owner_get(image->domain,function);
	if(!record)record=efi_image_ref(operation->provider?:image->current);
	if(!record)return EFI_INVALID_PARAMETER;
	if(!operation->provider){
		operation->provider=efi_image_callback_pin(record);
		if(!operation->provider){
			efi_image_unref(record);
			return EFI_ACCESS_DENIED;
		}
	}
	efi_status status=efi_guest_upcall_begin_arguments(image,owner,context,record,function,args,count,&efi_image_source_ops,operation);
	efi_image_unref(record);
	return status;
}

static efi_status begin_loadfile(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation){
	uintn_t function=0;
	if(mm_copy_from_user(operation->domain->mm,&function,operation->source.interface,sizeof(function)))return EFI_INVALID_PARAMETER;
	efi_image_source_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	parameters->size=0;
	operation->phase=EFI_SOURCE_QUERY_LOAD_FILE;
	uintn_t args[]={
		operation->source.interface,operation->argument_path+operation->matched,operation->boot_policy,
		operation->parameters+offsetof(efi_image_source_parameters,size),0,
	};
	return efi_image_source_call(image,owner,context,operation,function,args,ARRAY_SIZE(args));
}

static efi_status fallback(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation){
	efi_status status=EFI_NOT_FOUND;
	if((operation->kind==EFI_IMAGE_SOURCE_FILESYSTEM||operation->kind==EFI_IMAGE_SOURCE_FIRMWARE_VOLUME)&&!operation->boot_policy)
		status=select_protocol(operation,&gEfiLoadFile2ProtocolGuid,EFI_IMAGE_SOURCE_LOAD_FILE2);
	if(status!=EFI_SUCCESS&&operation->kind!=EFI_IMAGE_SOURCE_LOAD_FILE)
		status=select_protocol(operation,&gEfiLoadFileProtocolGuid,EFI_IMAGE_SOURCE_LOAD_FILE);
	if(status!=EFI_SUCCESS)return status;
	efi_image_call_put(operation->provider);
	operation->provider=NULL;
	operation->closing=false;
	operation->attempts=0;
	operation->size=operation->read=0;
	return begin_loadfile(image,owner,context,operation);
}

void efi_image_source_finish_bytes(
	efi_execution*image,cpu_context*context,efi_image_source_operation*operation,efi_status status,const void*bytes,size_t size
){
#if defined(HAVE_cpu_context_aarch64)
	if(status==EFI_SUCCESS&&!unchanged(operation))status=EFI_MEDIA_CHANGED;
	if(status==EFI_SUCCESS)status=efi_security_image_policy(operation->domain);
	if(status==EFI_SUCCESS){
		if(!efi_protocol_handle_valid(operation->domain,operation->parent->metadata))status=EFI_INVALID_PARAMETER;
		else status=efi_image_load_bytes(
			operation->domain,operation->parent->metadata,operation->path,operation->path_size,bytes,size,
			operation->source.handle,operation->matched,operation->output
		);
	}
	context->arm64.x0=status;
#else
	(void)image;
	(void)context;
	(void)status;
	(void)bytes;
	(void)size;
#endif
	(void)image;
	efi_image_source_release(operation);
}

void efi_image_source_finish(efi_execution*image,cpu_context*context,efi_image_source_operation*operation,efi_status status){
	void*bytes=NULL;
	size_t size=operation->size;
	if(status==EFI_SUCCESS){
		if(!operation->buffer||!size)status=EFI_LOAD_ERROR;
		else{
			bytes=vmalloc(size);
			if(!bytes)status=EFI_OUT_OF_RESOURCES;
			else if(mm_copy_from_user(
				operation->domain->mm,bytes,mm_pinned_phys(operation->buffer->memory),size
			))status=EFI_INVALID_PARAMETER;
		}
	}
	efi_image_source_finish_bytes(image,context,operation,status,bytes,size);
	vfree(bytes);
}

void efi_image_source_advance(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	efi_image_source_operation*operation=data;
	if(operation->kind==EFI_IMAGE_SOURCE_FILESYSTEM)efi_image_source_filesystem(image,owner,context,operation,status);
	else if(operation->kind==EFI_IMAGE_SOURCE_FIRMWARE_VOLUME)efi_image_source_fv(image,owner,context,operation,status);
	else efi_image_source_loadfile(image,owner,context,operation,status);
}

const efi_guest_call_ops efi_image_source_ops={.complete=efi_image_source_advance,.release=efi_image_source_release};

void efi_image_source_fallback(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status){
	if(status==EFI_NOT_FOUND||status==EFI_UNSUPPORTED||status==EFI_NO_MEDIA||status==EFI_DEVICE_ERROR){
		efi_status next=fallback(image,owner,context,operation);
		if(next==EFI_SUCCESS)return;
		if(next!=EFI_NOT_FOUND)status=next;
	}
	efi_image_source_finish(image,context,operation,status);
}

bool efi_service_image_load(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	uint64_t args[6];
	memcpy(args,context->arm64.gregs,sizeof(args));
	efi_domain*domain=image->domain;
	efi_status status=EFI_INVALID_PARAMETER;
	efi_image_source_operation*operation=NULL;
	if((!args[3]&&args[0]>1)||!efi_service_protocol_output(domain->mm,args[5],sizeof(uintn_t)))goto done;
	operation=zalloc(sizeof(*operation));
	if(!operation){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	operation->domain=efi_domain_ref(domain);
	operation->boot_policy=args[0];
	operation->output=args[5];
	operation->kind=EFI_IMAGE_SOURCE_FILESYSTEM;
	operation->parent=efi_image_find_get(domain,args[1]);
	if(!operation->parent)goto done;
	status=efi_security_image_policy(domain);
	if(status!=EFI_SUCCESS)goto done;
	if(args[2]){
		status=efi_protocol_read_path(domain,args[2],&operation->path,&operation->path_size);
		if(status!=EFI_SUCCESS)goto done;
	}
	if(args[3]){
		status=EFI_LOAD_ERROR;
		if(!args[4])goto done;
		status=EFI_OUT_OF_RESOURCES;
		if(args[4]>EFI_IMAGE_SOURCE_LIMIT)goto done;
		void*bytes=vmalloc(args[4]);
		if(!bytes)goto done;
		uintn_t device=0;
		size_t matched=0;
		if(operation->path)(void)efi_protocol_locate_path(domain,&gEfiDevicePathProtocolGuid,operation->path,operation->path_size,&device,&matched);
		if(mm_copy_from_user(domain->mm,bytes,args[3],args[4]))status=EFI_INVALID_PARAMETER;
		else status=efi_image_load_bytes(domain,args[1],operation->path,operation->path_size,bytes,args[4],device,matched,args[5]);
		vfree(bytes);
		goto done;
	}
	status=EFI_NOT_FOUND;
	if(!operation->path)goto done;
	status=select_protocol(operation,&gEfiFirmwareVolume2ProtocolGuid,EFI_IMAGE_SOURCE_FIRMWARE_VOLUME);
	if(status!=EFI_SUCCESS)status=select_protocol(operation,&gEfiSimpleFileSystemProtocolGuid,EFI_IMAGE_SOURCE_FILESYSTEM);
	/* FilePath-only paths are an additional VFS bootstrap namespace. */
	efi_device_path_protocol first;
	memcpy(&first,operation->path,sizeof(first));
	bool bare=status!=EFI_SUCCESS&&first.type==MEDIA_DEVICE_PATH&&first.sub_type==MEDIA_FILEPATH_DP;
	/* The File protocol would only ask to read what an unprivileged image runs. */
	bool ask=status==EFI_SUCCESS&&operation->kind==EFI_IMAGE_SOURCE_FILESYSTEM&&domain->private;
	if(bare||ask){
		void*bytes=NULL;
		size_t size=0,matched=0;
		uintn_t device=0;
		status=efi_provider_image_source(domain,operation->path,operation->path_size,true,&bytes,&size,&device,&matched);
		if(status==EFI_SUCCESS)status=efi_image_load_bytes(
			domain,args[1],operation->path,operation->path_size,bytes,size,device,matched,args[5]
		);
		vfree(bytes);
		/* Not a volume of ours, but of a driver the image brought. */
		if(bare||status!=EFI_NOT_FOUND)goto done;
	}
	operation->path_pages=round_up(operation->path_size,PAGE_SIZE)/PAGE_SIZE;
	status=efi_domain_allocate_owned(domain,efi_bs_data,operation->path_pages,VM_READ,&operation->argument_path);
	if(status!=EFI_SUCCESS)goto done;
	memcpy((void*)mm_phys_to_virt(operation->argument_path),operation->path,operation->path_size);
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&operation->parameters);
	if(status!=EFI_SUCCESS)goto done;
	if(operation->kind==EFI_IMAGE_SOURCE_FIRMWARE_VOLUME){
		status=efi_image_source_fv_begin(image,owner,context,operation);
		if(status==EFI_SUCCESS)return true;
		goto done;
	}
	if(operation->source.interface){
		status=efi_image_source_filesystem_prepare(operation);
		if(status!=EFI_SUCCESS){
			efi_image_source_fallback(image,owner,context,operation,status);
			return true;
		}
		efi_image_source_filesystem_begin(image,owner,context,operation);
		return true;
	}
	status=fallback(image,owner,context,operation);
	if(status==EFI_SUCCESS)return true;
done:
	efi_image_source_release(operation);
	context->arm64.x0=status;
	return true;
#else
	(void)image;
	(void)owner;
	(void)context;
	return false;
#endif
}
