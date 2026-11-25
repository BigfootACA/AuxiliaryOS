/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

/* More than one firmware table chunk is needed for this64MiB growth. */
#define EFI_EXIT_GROWTH_PAGES (64U*1024U*1024U/4096U+3U)

typedef enum efi_exit_trace_workload{
	EFI_EXIT_TRACE_SERVICE_FLOOD=2048,
}efi_exit_trace_workload;

static void*exit_notification_allocation;
static efi_status exit_notification_status;

static void efiapi exit_notification(efi_event event,void*context){
	efi_boot_services*boot=context;
	(void)event;
	exit_notification_status=boot->alloc_pool(
		efi_loader_data,256,&exit_notification_allocation
	);
}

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
	/* The first call prepared the handoff but did not freeze services. Refresh
	 * the key and cancel from an ExitBootServices notification after freezing. */
	size=capacity;
	status=boot->get_mem_map(&size,map,&key,&stride,&version);
	if(status!=EFI_SUCCESS)return status;
	efi_event exit_event=NULL;
	exit_notification_allocation=NULL;
	exit_notification_status=EFI_SUCCESS;
	if(boot->create_event(EVT_SIGNAL_EXIT_BOOT_SERVICES,TPL_NOTIFY,
		exit_notification,boot,&exit_event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	size=capacity;
	status=boot->get_mem_map(&size,map,&key,&stride,&version);
	if(status!=EFI_SUCCESS)return status;
	if(boot->exit_boot_services(image,key)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	if(exit_notification_status!=EFI_SUCCESS||!exit_notification_allocation)return EFI_DEVICE_ERROR;
	static const char16 rollback_name[]=L"BootExitRollback";
	static const efi_guid rollback_guid={0x8ce76a8f,0x5f2a,0x4d6b,{0x9a,0x0b,0x4c,0x17,0x8d,0x2e,0x61,0x30}};
	uint8_t rollback_value=0x42;
	if(system->runtime_services->set_var(
		rollback_name,&rollback_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
		sizeof(rollback_value),&rollback_value
	)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->exit_boot_services(image,0)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	if(boot->free_pool(exit_notification_allocation)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->close_event(exit_event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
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
