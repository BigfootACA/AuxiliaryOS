/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

static const efi_guid global_guid={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};

void*memcpy(void*destination,const void*source,size_t size){
	uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t index=0;index<size;index++)output[index]=input[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	uint8_t*output=destination;
	for(size_t index=0;index<size;index++)output[index]=(uint8_t)value;
	return destination;
}

static bool equal(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t index=0;index<size;index++)if(a[index]!=b[index])return false;
	return true;
}

static bool variable(efi_runtime_services*runtime,const char16*name,const void*expected,
	size_t expected_size,uint32_t expected_attributes,bool read_only){
	uint8_t data[256]={0};
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	if(runtime->get_var(name,&global_guid,&attributes,&size,data)!=EFI_SUCCESS||
		size!=expected_size||attributes!=expected_attributes||
		(expected_size&&!equal(data,expected,expected_size)))return false;
	if(read_only&&runtime->set_var(name,&global_guid,expected_attributes,size,data)!=EFI_WRITE_PROTECTED)
		return false;
	return true;
}

static bool path_variable(efi_runtime_services*runtime,const char16*name){
	uint8_t data[256];
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	if(runtime->get_var(name,&global_guid,&attributes,&size,data)!=EFI_SUCCESS||!size||
		attributes!=EFI_VARIABLE_ATTRIBUTE_NV_BS_RT)return false;
	return true;
}

static bool boot_option(efi_runtime_services*runtime){
	uint8_t data[256];
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	if(runtime->get_var(L"Boot0000",&global_guid,&attributes,&size,data)!=EFI_SUCCESS||
		size<sizeof(uint32_t)+sizeof(uint16_t)||attributes!=EFI_VARIABLE_ATTRIBUTE_NV_BS_RT)return false;
	return true;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	static const uint64_t indications=0;
	static const uint8_t language[]={'e','n','-','U','S',0};
	static const uint8_t language_codes[]={'e','n','-','U','S',';','e','n',0};
	static const uint16_t boot_number=0;
	(void)image;
	if(!system||!system->runtime_services)return EFI_LOAD_ERROR;
	efi_runtime_services*runtime=system->runtime_services;
	if(!variable(runtime,L"OsIndicationsSupported",&indications,sizeof(indications),
		EFI_VARIABLE_ATTRIBUTE_BS_RT,true)||
		!variable(runtime,L"PlatformLang",language,sizeof(language),
		EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false)||
		!variable(runtime,L"PlatformLangCodes",language_codes,sizeof(language_codes),
		EFI_VARIABLE_ATTRIBUTE_BS_RT,true)||
		!variable(runtime,L"BootCurrent",&boot_number,sizeof(boot_number),
		EFI_VARIABLE_ATTRIBUTE_BS_RT,true)||
		!variable(runtime,L"BootOrder",&boot_number,sizeof(boot_number),
		EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false)||
		!boot_option(runtime)||!path_variable(runtime,L"ConOut")||
		!path_variable(runtime,L"ErrOut"))return EFI_COMPROMISED_DATA;
	{
		uint8_t data[256];
		uintn_t size=sizeof(data);
		uint32_t attributes=0;
		efi_status status=runtime->get_var(L"ConIn",&global_guid,&attributes,&size,data);
		if(status!=EFI_NOT_FOUND&&(status!=EFI_SUCCESS||!size||
			attributes!=EFI_VARIABLE_ATTRIBUTE_NV_BS_RT))return EFI_COMPROMISED_DATA;
	}
	return EFI_SUCCESS;
}
