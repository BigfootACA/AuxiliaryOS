/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

/* More than one firmware table chunk is needed for this64MiB growth. */
#define EFI_EXIT_GROWTH_PAGES (64U*1024U*1024U/4096U+3U)

typedef enum efi_exit_trace_workload{
	EFI_EXIT_TRACE_SERVICE_FLOOD=2048,
}efi_exit_trace_workload;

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
	system->con_stdout->output_string(system->con_stdout,L"EFI boot exit validation probe starting\r\n");
	efi_boot_services*boot=system->boot_services;
	if(boot->exit_boot_services(image,0)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	if(boot->exit_boot_services(NULL,0)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	uintn_t size=0,key=0,stride=0;
	uint32_t version=0;
	if(boot->get_mem_map(&size,NULL,&key,&stride,&version)!=EFI_BUFFER_TOO_SMALL||!size||!stride)return EFI_DEVICE_ERROR;
	uintn_t capacity=size+256*stride;
	void*map=NULL;
	if(boot->alloc_pool(efi_loader_data,capacity,&map)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	size=capacity;
	efi_status status=boot->get_mem_map(&size,map,&key,&stride,&version);
	if(status!=EFI_SUCCESS)return status;
	if(boot->exit_boot_services(NULL,key)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	/* The first valid call prepares the real resources and invalidates its
	 * map. Returning from this app must release that prepared transaction. */
	status=boot->exit_boot_services(image,key);
	if(status!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	/* A new physical arena after preparation needs a new preservation plan. */
	efi_address growth={0};
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: grow arena\r\n");
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,EFI_EXIT_GROWTH_PAGES,&growth);
	if(status!=EFI_SUCCESS)return status;
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: capture map\r\n");
	size=capacity;
	status=boot->get_mem_map(&size,map,&key,&stride,&version);
	if(status!=EFI_SUCCESS)return status;
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: retry EBS\r\n");
	if(boot->exit_boot_services(image,key)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: free pages\r\n");
	if(boot->free_pages(growth,EFI_EXIT_GROWTH_PAGES)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->exit_boot_services(image,0)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	status=boot->free_pool(map);
	if(status!=EFI_SUCCESS)return status;
	/* Ordinary console/time polling after a failed boot exit must not evict
	 * its dedicated diagnostic stages. These are actual guest SVC calls. */
	system->con_stdout->output_string(system->con_stdout,L"EFI boot exit cancellation complete, service polling starting\r\n");
	for(unsigned i=0;i<EFI_EXIT_TRACE_SERVICE_FLOOD;i++){
		if(boot->stall(0)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	}
	return system->con_stdout->output_string(system->con_stdout,L"EFI boot exit validation and cancellation probe passed\r\n");
}
