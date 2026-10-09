/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

static const char16*volatile message=L"EFI runtime service probe passed\r\n";

static bool bytes_equal(const uint8_t*left,const uint8_t*right,size_t size){
	for(size_t i=0;i<size;i++)if(left[i]!=right[i])return false;
	return true;
}

efi_status efi_entry(efi_handle handle,efi_system_table*system){
	const char16 name[]=L"AuxiliaryOSRuntimeTest";
	const efi_guid vendor={0x0f6ec9ce,0x1c5d,0x4a1f,{0x9b,0x6b,0x31,0x75,0xa8,0x21,0x4e,0x4a}};
	const uint8_t expected[]={0x13,0x37,0x42,0x99};
	efi_runtime_services*runtime;
	efi_time time={0};
	efi_time_capabilities capabilities={0};
	uint8_t actual[sizeof(expected)]={0};
	uint32_t attributes=0,first_count=0,second_count=0;
	uintn_t size=sizeof(actual);
	uint64_t maximum=0,remaining=0,variable_max=0;
	if(!handle||!system||(runtime=system->runtime_services)==NULL)return EFI_LOAD_ERROR;
	if(runtime->get_time(&time,&capabilities)!=EFI_SUCCESS||time.year<1900||time.month<1||time.month>12||
		time.day<1||time.day>31||time.hour>23||time.minute>59||time.second>59)return EFI_DEVICE_ERROR;
	if(runtime->set_var(name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(expected),(void*)expected)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if(runtime->get_var(name,&vendor,&attributes,&size,actual)!=EFI_SUCCESS||size!=sizeof(expected)||
		attributes!=EFI_VARIABLE_BOOTSERVICE_ACCESS||!bytes_equal(actual,expected,sizeof(expected)))return EFI_COMPROMISED_DATA;
	if(runtime->query_var_info(EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)!=EFI_SUCCESS||
		!maximum||remaining>=maximum||variable_max<sizeof(expected))return EFI_COMPROMISED_DATA;
	if(runtime->get_next_high_mono_count(&first_count)!=EFI_SUCCESS||
		runtime->get_next_high_mono_count(&second_count)!=EFI_SUCCESS||second_count!=first_count+1)return EFI_COMPROMISED_DATA;
	if(runtime->set_var(name,&vendor,0,0,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	size=sizeof(actual);
	if(runtime->get_var(name,&vendor,NULL,&size,actual)!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,(char16*)message);
}
