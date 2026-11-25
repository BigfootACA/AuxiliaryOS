/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"source-private.h"
#include"../../providers/provider-private.h"

efi_status efi_image_source_fv_begin(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation){
	size_t remaining=operation->path_size-operation->matched;
	if(remaining!=sizeof(media_fw_vol_filepath_device_path)+sizeof(efi_device_path_protocol))return EFI_INVALID_PARAMETER;
	media_fw_vol_filepath_device_path file;
	memcpy(&file,(uint8_t*)operation->path+operation->matched,sizeof(file));
	if(file.header.type!=MEDIA_DEVICE_PATH||file.header.sub_type!=MEDIA_PIWG_FW_FILE_DP||
		file.header.length!=sizeof(file))return EFI_INVALID_PARAMETER;
	uintn_t function=0;
	size_t offset=offsetof(efi_firmware_volume2_protocol,read_section);
	if(operation->source.interface>UINTN_MAX-offset||
		mm_copy_from_user(operation->domain->mm,&function,operation->source.interface+offset,sizeof(function)))return EFI_INVALID_PARAMETER;
	if(!function)return EFI_UNSUPPORTED;
	efi_image_source_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	parameters->info_guid=file.fv_file_name;
	parameters->file=0;
	parameters->size=0;
	parameters->authentication=0;
	efi_section_type type=operation->phase==EFI_SOURCE_READ_TE_SECTION?EFI_SECTION_TE:EFI_SECTION_PE32;
	operation->phase=type==EFI_SECTION_TE?EFI_SOURCE_READ_TE_SECTION:EFI_SOURCE_READ_FV_SECTION;
	uintn_t args[]={
		operation->source.interface,operation->parameters+offsetof(efi_image_source_parameters,info_guid),type,0,
		operation->parameters+offsetof(efi_image_source_parameters,file),operation->parameters+offsetof(efi_image_source_parameters,size),
		operation->parameters+offsetof(efi_image_source_parameters,authentication),
	};
	return efi_image_source_call(image,owner,context,operation,function,args,ARRAY_SIZE(args));
}

void efi_image_source_fv(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status){
	efi_domain*domain=operation->domain;
	efi_image_source_parameters parameters={0};
	if(mm_copy_from_user(domain->mm,&parameters,operation->parameters,sizeof(parameters)))status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS)status=efi_security_authentication_status(parameters.authentication);
	void*bytes=NULL;
	if(status==EFI_SUCCESS){
		size_t extent=0;
		if(!parameters.size)status=EFI_LOAD_ERROR;
		else if(parameters.size>EFI_IMAGE_SOURCE_LIMIT)status=EFI_OUT_OF_RESOURCES;
		else if(efi_domain_pool_extent(domain,parameters.file,&extent)!=EFI_SUCCESS||parameters.size>extent)status=EFI_INVALID_PARAMETER;
		else{
			bytes=vmalloc(parameters.size);
			if(!bytes)status=EFI_OUT_OF_RESOURCES;
			else{
				status=efi_domain_consume_pool(
					domain,parameters.file,bytes,parameters.size
				);
				if(status==EFI_SUCCESS)parameters.file=0;
			}
		}
	}
	/* The method transfers ownership only of an actual AllocatePool result.
	 * Invalid foreign/object pointers never reach the page-release helpers. */
	if(parameters.file)(void)efi_domain_consume_pool(domain,parameters.file,NULL,0);
	((efi_image_source_parameters*)mm_phys_to_virt(operation->parameters))->file=0;
	if(status==EFI_SUCCESS){
		efi_image_source_finish_bytes(image,context,operation,status,bytes,parameters.size);
		vfree(bytes);
		return;
	}
	vfree(bytes);
	if(status==EFI_NOT_FOUND&&operation->phase==EFI_SOURCE_READ_FV_SECTION){
		operation->phase=EFI_SOURCE_READ_TE_SECTION;
		status=efi_image_source_fv_begin(image,owner,context,operation);
		if(status==EFI_SUCCESS)return;
	}
	efi_image_source_fallback(image,owner,context,operation,status);
}
