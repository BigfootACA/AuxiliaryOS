/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/guids/runtime_properties.h>
#include<efi/guids/memory_attributes.h>
#include<efi/guids/debug_image_info.h>

static bool p0_same_guid(const efi_guid*first,const efi_guid*second){
	const uint8_t*left=(const void*)first,*right=(const void*)second;
	for(size_t index=0;index<sizeof(*first);index++)if(left[index]!=right[index])return false;
	return true;
}

static void*p0_table(efi_system_table*system,const efi_guid*guid){
	for(uintn_t index=0;index<system->entries;index++)
		if(p0_same_guid(&system->cfg_table[index].guid,guid))return system->cfg_table[index].table;
	return NULL;
}

static bool p0_backing(const void*map,uintn_t bytes,uintn_t stride,uintn_t address,uintn_t length,efi_memory_type type){
	if(!address||!length||address>UINTPTR_MAX-length||stride<sizeof(efi_memory_descriptor))return false;
	while(length){
		uintn_t covered=0;
		for(uintn_t offset=0;offset+stride<=bytes;offset+=stride){
			const efi_memory_descriptor*descriptor=(const void*)((const uint8_t*)map+offset);
			uintn_t start=descriptor->physical_start.uintn;
			if(descriptor->pages>UINTPTR_MAX/4096)return false;
			uintn_t size=descriptor->pages*4096;
			if(address<start||address-start>=size)continue;
			if(descriptor->type!=type||!!(descriptor->attribute&EFI_MEMORY_RUNTIME)!=(type==efi_rs_data)||
				!(descriptor->attribute&EFI_MEMORY_XP))return false;
			covered=size-(address-start);
			if(covered>length)covered=length;
			break;
		}
		if(!covered)return false;
		address+=covered;
		length-=covered;
	}
	return true;
}

static bool p0_reserved(const void*map,uintn_t bytes,uintn_t stride,uintn_t address,uintn_t length){
	return p0_backing(map,bytes,stride,address,length,efi_rs_data);
}

static bool p0_after_exit(efi_system_table*system,const void*map,uintn_t bytes,uintn_t stride){
	const efi_guid properties_guid=EFI_RT_PROPERTIES_TABLE_GUID;
	const efi_guid attributes_guid=EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
	const efi_guid debug_guid=EFI_DEBUG_IMAGE_INFO_TABLE_GUID;
	efi_rt_properties_table*properties=p0_table(system,&properties_guid);
	efi_memory_attributes_table*attributes=p0_table(system,&attributes_guid);
	efi_debug_image_info_table_header*debug=p0_table(system,&debug_guid);
	if(!properties||!attributes||!debug||system->boot_services)return false;
	if(!p0_reserved(map,bytes,stride,(uintn_t)system,sizeof(*system))||
		!p0_reserved(map,bytes,stride,(uintn_t)system->cfg_table,system->entries*sizeof(*system->cfg_table))||
		!p0_reserved(map,bytes,stride,(uintn_t)properties,sizeof(*properties))||
		!p0_backing(map,bytes,stride,(uintn_t)attributes,
			sizeof(*attributes)+attributes->entry_count*attributes->descriptor_size,efi_bs_data)||
		!p0_reserved(map,bytes,stride,(uintn_t)debug,sizeof(*debug))||
		!p0_reserved(map,bytes,stride,debug->efi_debug_image_info_table,4096))return false;
	if(attributes->descriptor_size!=sizeof(efi_memory_descriptor)||!attributes->entry_count||
		debug->update_status&EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS||!debug->table_size)return false;
	efi_debug_image_info*entries=(void*)debug->efi_debug_image_info_table;
	for(uint32_t index=0;index<debug->table_size;index++){
		if(!p0_reserved(map,bytes,stride,entries[index].normal_image,sizeof(efi_debug_image_info_normal)))return false;
		efi_debug_image_info_normal*normal=(void*)entries[index].normal_image;
		if(!p0_reserved(map,bytes,stride,normal->loaded_image_protocol_instance,sizeof(efi_loaded_image_protocol))||
			!p0_reserved(map,bytes,stride,normal->image_handle,sizeof(uintn_t)))return false;
		efi_loaded_image_protocol*loaded=(void*)normal->loaded_image_protocol_instance;
		if(loaded->file_path&&!p0_reserved(map,bytes,stride,(uintn_t)loaded->file_path,sizeof(*loaded->file_path)))return false;
	}
	efi_runtime_services*runtime=system->runtime_services;
	uint32_t supported=properties->runtime_services_supported;
	uint32_t expected=EFI_RT_SUPPORTED_GET_TIME|EFI_RT_SUPPORTED_GET_VARIABLE|EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME|
		EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT|EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO;
	if(supported!=expected)return false;
	efi_time time={0};
	bool enabled=false,pending=false;
	char16 name[256]=L"P0MissingRuntimeVariable";
	efi_guid guid={0x98229a71,0x4054,0x44d7,{0x80,0xe9,0x11,0x32,0x22,0x10,0x88,0x90}};
	uintn_t size=0;
	uint32_t count=0;
	uint64_t maximum,remaining,variable;
	uint32_t flags=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	efi_status statuses[]={
		runtime->get_time(&time,NULL),runtime->set_time(&time),
		runtime->get_wakeup_time(&enabled,&pending,&time),runtime->set_wakeup_time(false,NULL),
		runtime->get_var(name,&guid,NULL,&size,NULL),runtime->set_var(name,&guid,flags,0,NULL),
		runtime->get_next_high_mono_count(&count),runtime->query_var_info(flags,&maximum,&remaining,&variable),
	};
	name[0]=0;
	size=sizeof(name);
	efi_status next=runtime->get_next_var_name(&size,name,&guid);
	if(statuses[0]!=EFI_SUCCESS||statuses[4]!=EFI_NOT_FOUND||statuses[6]!=EFI_SUCCESS||!count||
		statuses[7]!=EFI_SUCCESS||!maximum||!variable||(next!=EFI_SUCCESS&&next!=EFI_NOT_FOUND))return false;
	if(statuses[1]!=EFI_WRITE_PROTECTED||statuses[3]!=EFI_WRITE_PROTECTED||statuses[5]!=EFI_WRITE_PROTECTED)return false;
	if((supported&EFI_RT_SUPPORTED_GET_WAKEUP_TIME)&&statuses[2]==EFI_UNSUPPORTED)return false;
	return true;
}
