/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_from_text.h>

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static bool equal(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<size;i++)if(a[i]!=b[i])return false;
	return true;
}

static bool check(efi_system_table*system,bool success,char16*message){
	if(!success)system->con_stdout->output_string(system->con_stdout,message);
	return success;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
	const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
	const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;
	efi_boot_services*boot=system->boot_services;
	efi_device_path_utilities_protocol*utilities=NULL;
	efi_device_path_to_text_protocol*to_text=NULL;
	efi_device_path_from_text_protocol*from_text=NULL;
	if(boot->locate_proto(&utilities_guid,NULL,(void**)&utilities)!=EFI_SUCCESS||!utilities||
		boot->locate_proto(&to_text_guid,NULL,(void**)&to_text)!=EFI_SUCCESS||!to_text||
		boot->locate_proto(&from_text_guid,NULL,(void**)&from_text)!=EFI_SUCCESS||!from_text)return EFI_NOT_FOUND;
	const uint8_t bytes[]={1,1,6,0,2,0x1f,0x7f,0xff,4,0};
	const uint8_t multiple[]={1,1,6,0,2,0x1f,0x7f,1,4,0,1,1,6,0,0,0,0x7f,0xff,4,0};
	const char16 text[]=L"Pci(0x1f,0x2)";
	const efi_device_path_protocol*path=(const void*)bytes;
	bool success=true;
	success&=check(system,utilities->get_device_path_size(path)==sizeof(bytes),L"FAIL: installed DevicePath size\r\n");
	efi_device_path_protocol*copy=utilities->duplicate_device_path(path);
	bool valid=copy&&(uintn_t)copy<MAX_BIT;
	success&=check(system,valid&&equal(copy,bytes,sizeof(bytes)),L"FAIL: installed DevicePath duplicate\r\n");
	if(valid)success&=boot->free_pool(copy)==EFI_SUCCESS;
	char16*converted=to_text->convert_device_path_to_text(path,false,false);
	valid=converted&&(uintn_t)converted<MAX_BIT;
	success&=check(system,valid&&equal(converted,text,sizeof(text)),L"FAIL: installed DevicePath to text\r\n");
	if(valid)success&=boot->free_pool(converted)==EFI_SUCCESS;
	copy=from_text->convert_text_to_device_path(text);
	valid=copy&&(uintn_t)copy<MAX_BIT;
	success&=check(system,valid&&equal(copy,bytes,sizeof(bytes)),L"FAIL: installed DevicePath from text\r\n");
	if(valid)success&=boot->free_pool(copy)==EFI_SUCCESS;
	success&=check(system,utilities->is_device_path_multi_instance((const void*)multiple),L"FAIL: installed DevicePath true\r\n");
	success&=check(system,!utilities->is_device_path_multi_instance(path),L"FAIL: installed DevicePath false\r\n");
	success&=check(system,!from_text->convert_text_to_device_path(L"Unsupported(0)"),L"FAIL: installed DevicePath unsupported NULL\r\n");
	success&=check(system,!from_text->convert_text_to_device_node(NULL),L"FAIL: installed DevicePath invalid NULL\r\n");
	uint8_t malformed[]={1,1,0,0};
	success&=check(system,!utilities->duplicate_device_path((const void*)malformed),L"FAIL: installed DevicePath malformed NULL\r\n");
	success&=check(system,!to_text->convert_device_path_to_text((const void*)malformed,false,false),L"FAIL: installed DevicePath malformed text NULL\r\n");
	return success?EFI_SUCCESS:EFI_COMPROMISED_DATA;
}
