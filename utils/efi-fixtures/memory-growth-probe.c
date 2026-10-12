/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

#define GROWTH_PROBE_PAGES 4099U
#define GROWTH_PROBE_BYTES (GROWTH_PROBE_PAGES*4096U)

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

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	efi_address pages={0};
	void*pool=NULL;
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,GROWTH_PROBE_PAGES,&pages)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(boot->alloc_pool(efi_bs_data,GROWTH_PROBE_BYTES,&pool)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(boot->free_pool((void*)pages.uintn)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	if(boot->free_pages((efi_address){.uintn=(uintn_t)pool},1)!=EFI_NOT_FOUND)return EFI_DEVICE_ERROR;
	boot->set_mem((void*)pages.uintn,GROWTH_PROBE_BYTES,0x5a);
	boot->copy_mem(pool,(void*)pages.uintn,GROWTH_PROBE_BYTES);
	const uint8_t*copy=pool;
	for(size_t i=0;i<GROWTH_PROBE_BYTES;i+=4096)if(copy[i]!=0x5a)return EFI_DEVICE_ERROR;
	if(copy[GROWTH_PROBE_BYTES-1]!=0x5a)return EFI_DEVICE_ERROR;
	uint32_t crc;
	if(boot->calculate_crc32(pool,GROWTH_PROBE_BYTES,&crc)!=EFI_SUCCESS||crc!=UINT32_C(0xbb6759cb))return EFI_DEVICE_ERROR;
	if(boot->free_pool(pool)!=EFI_SUCCESS||boot->free_pages(pages,GROWTH_PROBE_PAGES)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI large allocation and memory services passed\r\n");
}
