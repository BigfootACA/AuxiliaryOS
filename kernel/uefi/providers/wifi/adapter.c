/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"

static efi_status adapter_get(
	efi_domain*domain,efi_wifi_station*station,uint64_t type_address,uint64_t block_address,uint64_t size_address
){
	efi_guid type;
	uintn_t block=0,size=0;
	if(!type_address||!block_address||!size_address||
		mm_copy_from_user(domain->mm,&type,(uintn_t)type_address,sizeof(type)))
		return EFI_INVALID_PARAMETER;
	bool is_state=!memcmp(&type,&gEfiAdapterInfoMediaStateGuid,sizeof(type));
	bool is_type=!memcmp(&type,&gEfiAdapterInfoMediaTypeGuid,sizeof(type));
	if(!is_state&&!is_type)return EFI_UNSUPPORTED;
	size=is_state?sizeof(efi_adapter_info_media_state):sizeof(efi_adapter_info_media_type);
	uintn_t guest=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,size,&guest);
	if(status!=EFI_SUCCESS)return status;
	if(is_state){
		efi_adapter_info_media_state*state=(void*)mm_phys_to_virt(guest);
		status=efi_wifi_media_state(domain,station,&state->media_state);
		if(status!=EFI_SUCCESS)goto fail;
	}else{
		efi_adapter_info_media_type*media=(void*)mm_phys_to_virt(guest);
		status=efi_wifi_media_type(domain,station,&media->media_type);
		if(status!=EFI_SUCCESS)goto fail;
	}
	block=guest;
	if(mm_copy_to_user(domain->mm,(uintn_t)block_address,&block,sizeof(block))||
		mm_copy_to_user(domain->mm,(uintn_t)size_address,&size,sizeof(size))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	return EFI_SUCCESS;
fail:
	efi_domain_free_pool(domain,guest);
	return status;
}

static efi_status adapter_types(efi_domain*domain,uint64_t types_address,uint64_t count_address){
	uintn_t guest=0,count=2;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,count*sizeof(efi_guid),&guest);
	if(status!=EFI_SUCCESS)return status;
	efi_guid*types=(void*)mm_phys_to_virt(guest);
	types[0]=gEfiAdapterInfoMediaStateGuid;
	types[1]=gEfiAdapterInfoMediaTypeGuid;
	uintn_t pointer=guest;
	if(!types_address||!count_address||
		mm_copy_to_user(domain->mm,(uintn_t)types_address,&pointer,sizeof(pointer))||
		mm_copy_to_user(domain->mm,(uintn_t)count_address,&count,sizeof(count))){
		efi_domain_free_pool(domain,guest);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_wifi_adapter_call(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_method method,const uint64_t*args
){
	(void)state;
	if(method==EFI_WIFI_ADAPTER_GET)return adapter_get(domain,station,args[1],args[2],args[3]);
	if(method==EFI_WIFI_ADAPTER_SET)return EFI_UNSUPPORTED;
	if(method==EFI_WIFI_ADAPTER_TYPES)return adapter_types(domain,args[1],args[2]);
	return EFI_UNSUPPORTED;
}
