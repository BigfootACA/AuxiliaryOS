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

static bool p0_backing(const void*map,uintn_t bytes,uintn_t stride,uintn_t address,uintn_t length,
	efi_memory_type type,uint64_t required_attributes){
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
				(descriptor->attribute&required_attributes)!=required_attributes)return false;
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
	return p0_backing(map,bytes,stride,address,length,efi_rs_data,0);
}

static uint32_t p0_fdt_u32(const uint8_t*data){
	return (uint32_t)data[0]<<24|(uint32_t)data[1]<<16|(uint32_t)data[2]<<8|data[3];
}

static bool p0_fdt_string(const uint8_t*value,size_t length,const char*expected){
	size_t expected_length=0;
	while(expected[expected_length])expected_length++;
	if(length!=expected_length+1||value[expected_length])return false;
	for(size_t index=0;index<expected_length;index++)if(value[index]!=(uint8_t)expected[index])return false;
	return true;
}

static bool p0_fdt_string_list(const uint8_t*value,size_t length,const char*expected){
	while(length){
		size_t item_length=0;
		while(item_length<length&&value[item_length])item_length++;
		if(item_length==length)return false;
		if(p0_fdt_string(value,item_length+1,expected))return true;
		value+=item_length+1;
		length-=item_length+1;
	}
	return false;
}

static bool p0_fdt_has_psci(const uint8_t*fdt,uintn_t total){
	uintn_t structure_offset=p0_fdt_u32(fdt+8),strings_offset=p0_fdt_u32(fdt+12);
	uintn_t strings_size=p0_fdt_u32(fdt+32),structure_size=p0_fdt_u32(fdt+36);
	if(p0_fdt_u32(fdt)!=UINT32_C(0xd00dfeed)||total<40||
		structure_offset<40||strings_offset<40||structure_offset>total||strings_offset>total||
		structure_size>total-structure_offset||strings_size>total-strings_offset)return false;
	const uint8_t*cursor=fdt+structure_offset,*end=cursor+structure_size,*strings=fdt+strings_offset;
	bool psci_node[32]={0},compatible[32]={0},method[32]={0};
	uintn_t depth=0;
	while(cursor<end){
		if((uintn_t)(end-cursor)<sizeof(uint32_t))return false;
		uint32_t token=p0_fdt_u32(cursor);
		cursor+=sizeof(uint32_t);
		if(token==1){
			const uint8_t*name=cursor;
			while(cursor<end&&*cursor)cursor++;
			if(cursor==end||depth>=sizeof(psci_node)/sizeof(psci_node[0]))return false;
			psci_node[depth]=depth==1&&p0_fdt_string(name,(size_t)(cursor-name)+1,"psci");
			compatible[depth]=false;
			method[depth]=false;
			cursor++;
			cursor=fdt+(((uintn_t)(cursor-fdt)+3)&~(uintn_t)3);
			if(cursor>end)return false;
			depth++;
		}else if(token==2){
			if(!depth)return false;
			uintn_t node=--depth;
			if(psci_node[node]&&compatible[node]&&method[node])return true;
		}else if(token==3){
			if((uintn_t)(end-cursor)<2*sizeof(uint32_t)||!depth)return false;
			uintn_t length=p0_fdt_u32(cursor),name_offset=p0_fdt_u32(cursor+sizeof(uint32_t));
			cursor+=2*sizeof(uint32_t);
			if(length>(uintn_t)(end-cursor)||name_offset>=strings_size)return false;
			const uint8_t*name=strings+name_offset,*value=cursor;
			uintn_t name_length=0;
			while(name_offset+name_length<strings_size&&name[name_length])name_length++;
			if(name_offset+name_length>=strings_size)return false;
			uintn_t node=depth-1;
			if(psci_node[node]&&p0_fdt_string(name,name_length+1,"compatible"))
				compatible[node]=p0_fdt_string_list(value,length,"arm,psci-0.2")||
					p0_fdt_string_list(value,length,"arm,psci-1.0");
			if(psci_node[node]&&p0_fdt_string(name,name_length+1,"method"))
				method[node]=p0_fdt_string(value,length,"hvc")||p0_fdt_string(value,length,"smc");
			uintn_t padded=(length+3)&~(uintn_t)3;
			if(padded>(uintn_t)(end-cursor))return false;
			cursor+=padded;
		}else if(token==4)continue;
		else if(token==9)return false;
		else return false;
	}
	return false;
}

static bool p0_psci_available(efi_system_table*system,const void*map,uintn_t bytes,uintn_t stride){
	const efi_guid fdt_guid={0xB1B621D5,0xF19C,0x41A5,{0x83,0x0B,0xD9,0x15,0x2C,0x69,0xAA,0xE0}};
	const uint8_t*fdt=p0_table(system,&fdt_guid);
	if(!fdt||!p0_backing(map,bytes,stride,(uintn_t)fdt,40,efi_acpi_reclaim_memory,0))return false;
	uintn_t total=p0_fdt_u32(fdt+4);
	return total>=40&&p0_backing(map,bytes,stride,(uintn_t)fdt,total,efi_acpi_reclaim_memory,0)&&
		p0_fdt_has_psci(fdt,total);
}

static bool p0_runtime_data(const void*map,uintn_t bytes,uintn_t stride,
	const efi_memory_attributes_table*attributes,uintn_t address,uintn_t length){
	uintn_t descriptor_size=attributes->descriptor_size;
	uintn_t entries=attributes->entry_count;
	if(!descriptor_size||entries>(UINTPTR_MAX-sizeof(*attributes))/descriptor_size)return false;
	/* GetMemoryMap omits XP; the Runtime Memory Attributes Table carries it. */
	return p0_reserved(map,bytes,stride,address,length)&&p0_backing(
		(const uint8_t*)attributes+sizeof(*attributes),entries*descriptor_size,descriptor_size,
		address,length,efi_rs_data,EFI_MEMORY_XP
	);
}

static bool p0_after_exit(efi_system_table*system,const void*map,uintn_t bytes,uintn_t stride){
	const efi_guid properties_guid=EFI_RT_PROPERTIES_TABLE_GUID;
	const efi_guid attributes_guid=EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
	const efi_guid debug_guid=EFI_DEBUG_IMAGE_INFO_TABLE_GUID;
	efi_rt_properties_table*properties=p0_table(system,&properties_guid);
	efi_memory_attributes_table*attributes=p0_table(system,&attributes_guid);
	efi_debug_image_info_table_header*debug=p0_table(system,&debug_guid);
	if(!properties||!attributes||!debug||system->boot_services)return false;
	if(attributes->descriptor_size!=sizeof(efi_memory_descriptor)||!attributes->entry_count||
		attributes->entry_count>(UINTPTR_MAX-sizeof(*attributes))/attributes->descriptor_size||
		debug->update_status&EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS||!debug->table_size||
		debug->table_size>4096/sizeof(efi_debug_image_info))return false;
	uintn_t attributes_size=sizeof(*attributes)+attributes->entry_count*attributes->descriptor_size;
	if(!p0_runtime_data(map,bytes,stride,attributes,(uintn_t)system,sizeof(*system))||
		!p0_runtime_data(map,bytes,stride,attributes,(uintn_t)system->cfg_table,
			system->entries*sizeof(*system->cfg_table))||
		!p0_runtime_data(map,bytes,stride,attributes,(uintn_t)properties,sizeof(*properties))||
		!p0_backing(map,bytes,stride,(uintn_t)attributes,attributes_size,efi_bs_data,0)||
		!p0_runtime_data(map,bytes,stride,attributes,(uintn_t)debug,sizeof(*debug))||
		!p0_runtime_data(map,bytes,stride,attributes,debug->efi_debug_image_info_table,4096))return false;
	efi_debug_image_info*entries=(void*)debug->efi_debug_image_info_table;
	for(uint32_t index=0;index<debug->table_size;index++){
		if(!p0_runtime_data(map,bytes,stride,attributes,entries[index].normal_image,
			sizeof(efi_debug_image_info_normal)))return false;
		efi_debug_image_info_normal*normal=(void*)entries[index].normal_image;
		if(!p0_runtime_data(map,bytes,stride,attributes,normal->loaded_image_protocol_instance,
			sizeof(efi_loaded_image_protocol))||
			!p0_runtime_data(map,bytes,stride,attributes,normal->image_handle,sizeof(uintn_t)))return false;
		efi_loaded_image_protocol*loaded=(void*)normal->loaded_image_protocol_instance;
		if(loaded->file_path&&!p0_runtime_data(map,bytes,stride,attributes,
			(uintn_t)loaded->file_path,sizeof(*loaded->file_path)))return false;
	}
	efi_runtime_services*runtime=system->runtime_services;
	uint32_t supported=properties->runtime_services_supported;
	uint32_t expected=EFI_RT_SUPPORTED_GET_TIME|EFI_RT_SUPPORTED_GET_VARIABLE|EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME|
		EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT|EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO|
		EFI_RT_SUPPORTED_SET_TIME;
	if(p0_psci_available(system,map,bytes,stride))expected|=EFI_RT_SUPPORTED_RESET_SYSTEM;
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
	if(statuses[1]!=EFI_SUCCESS||statuses[3]!=EFI_WRITE_PROTECTED||statuses[5]!=EFI_WRITE_PROTECTED)return false;
	if((supported&EFI_RT_SUPPORTED_GET_WAKEUP_TIME)&&statuses[2]==EFI_UNSUPPORTED)return false;
	return true;
}
