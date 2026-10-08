/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>

static const char16*volatile message=L"EFI native service probe passed\r\n";
static efi_allocate_pool original_allocate;
static volatile unsigned hooked;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

static efi_status allocation_hook(efi_memory_type type,uintn_t size,void**buffer){
	hooked++;
	return original_allocate(type,size,buffer);
}

static uint32_t checksum(const void*data,size_t size){
	const uint8_t*bytes=data;
	uint32_t value=UINT32_MAX;
	for(size_t i=0;i<size;i++){
		value^=bytes[i];
		for(unsigned bit=0;bit<8;bit++)value=(value>>1)^((value&1)?0xEDB88320U:0);
	}
	return value^UINT32_MAX;
}

efi_status efi_entry(efi_handle handle,efi_system_table*system){
#if defined(EFI_PROBE_FAULT)
	(void)handle;
	(void)system;
	(void)message;
	__asm__ volatile("mov x9, xzr; ldr xzr, [x9]":::"x9","memory");
	return EFI_ABORTED;
#elif defined(EFI_PROBE_ERROR)
	(void)handle;
	(void)system;
	(void)message;
	return EFI_OUT_OF_RESOURCES;
#elif defined(EFI_PROBE_HOLD)
	(void)handle;
	(void)message;
	for(;;)system->boot_services->stall(10000);
#else
	const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	efi_boot_services*boot;
	void*pool=NULL;
	efi_address pages={0};
	uint32_t crc=0;
	uintn_t columns=0,rows=0,map_size=0,key=0,desc_size=0;
	uint32_t version=0;
	efi_boot_services copy;
	if(!handle||!system||system->header.sign!=EFI_SYSTEM_TABLE_SIGNATURE)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	if(!boot||!system->runtime_services||!system->con_stdout)return EFI_LOAD_ERROR;
	copy=*boot;
	copy.header.crc32=0;
	if(checksum(&copy,sizeof(copy))!=boot->header.crc32)return EFI_CRC_ERROR;
	if(boot->handle_proto(handle,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->system_table!=system)return EFI_NOT_FOUND;
	if(boot->free_pages((efi_address){.ptr=system},1)!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	if(boot->free_pool(system)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	original_allocate=boot->alloc_pool;
	boot->alloc_pool=allocation_hook;
	if(boot->alloc_pool(efi_bs_data,64,&pool)!=EFI_SUCCESS||!pool||hooked!=1)return EFI_OUT_OF_RESOURCES;
	boot->alloc_pool=original_allocate;
	boot->set_mem(pool,64,0x5A);
	for(size_t i=0;i<64;i++)if(((uint8_t*)pool)[i]!=0x5A)return EFI_COMPROMISED_DATA;
	if(boot->free_pool((uint8_t*)pool+1)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(boot->free_pages((efi_address){.ptr=pool},1)!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	if(boot->free_pool(pool)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,3,&pages)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(boot->free_pages((efi_address){.uintn=pages.uintn+4096},1)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->free_pages(pages,3)!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	if(boot->free_pages(pages,1)!=EFI_SUCCESS||boot->free_pages((efi_address){.uintn=pages.uintn+8192},1)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->calculate_crc32("123456789",9,&crc)!=EFI_SUCCESS||crc!=0xCBF43926U)return EFI_CRC_ERROR;
	if(system->con_stdout->query_mode(system->con_stdout,0,&columns,&rows)!=EFI_SUCCESS||columns!=80||rows!=25)return EFI_DEVICE_ERROR;
	if(boot->get_mem_map(&map_size,NULL,&key,&desc_size,&version)!=EFI_UNSUPPORTED)return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,(char16*)message);
#endif
}
