/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

/* More than one firmware table chunk is needed for this64MiB growth. */
#define EFI_EXIT_GROWTH_PAGES (64U*1024U*1024U/4096U+3U)

typedef enum efi_exit_trace_workload{
	EFI_EXIT_TRACE_SERVICE_FLOOD=2048,
}efi_exit_trace_workload;

static efi_boot_services*exit_boot;
static efi_runtime_services*exit_runtime;
static volatile efi_status before_exit_status;
static volatile efi_status before_exit_alloc_status;
static volatile efi_status before_exit_variable_status;
static volatile efi_status after_exit_variable_status;
static volatile unsigned exit_notify_count;
static volatile efi_status exit_alloc_status;
static void*exit_pool;
static void*before_exit_pool;
static efi_memory_descriptor direct_ebs_map[4096];
static const efi_guid before_exit_group={0x8be0e274,0x3970,0x4b44,{0x80,0xc5,0x1a,0xb9,0x50,0x2f,0x3b,0xfc}};
static const efi_guid exit_group={0x27abf055,0xb1b8,0x4c26,{0x80,0x48,0x74,0x8f,0x37,0xba,0xa2,0xdf}};
static const efi_guid before_exit_variable_guid={0x0f5f1f44,0x71d8,0x4a1c,{0x9d,0x4a,0x4e,0x0f,0x7f,0x43,0x2a,0x16}};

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

static efi_status direct_ebs_noalloc_probe(efi_handle image,efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	uintn_t size=sizeof(direct_ebs_map),key=0,stride=0;
	uint32_t version=0;
	efi_status status=boot->get_mem_map(&size,direct_ebs_map,&key,&stride,&version);
	if(status!=EFI_SUCCESS||!size||!stride){
		system->con_stdout->output_string(
			system->con_stdout,L"EFI_NOALLOC_DIRECT_EBS_FAIL: initial GetMemoryMap failed\r\n"
		);
		return EFI_DEVICE_ERROR;
	}
	status=boot->exit_boot_services(image,key);
	if(status!=EFI_INVALID_PARAMETER){
		if(status==EFI_NOT_READY)
			system->con_stdout->output_string(
				system->con_stdout,L"EFI_NOALLOC_DIRECT_EBS_RED: EBS returned EFI_NOT_READY without prior AllocatePages/Pool\r\n"
			);
		else system->con_stdout->output_string(
			system->con_stdout,L"EFI_NOALLOC_DIRECT_EBS_FAIL: first EBS did not request a map retry\r\n"
		);
		return EFI_DEVICE_ERROR;
	}
	uintn_t retry_size=sizeof(direct_ebs_map),retry_key=0,retry_stride=0;
	uint32_t retry_version=0;
	status=boot->get_mem_map(&retry_size,direct_ebs_map,&retry_key,&retry_stride,&retry_version);
	if(status!=EFI_SUCCESS||retry_key==key||!retry_size||!retry_stride){
		system->con_stdout->output_string(
			system->con_stdout,L"EFI_NOALLOC_DIRECT_EBS_FAIL: retry GetMemoryMap did not refresh the key\r\n"
		);
		return EFI_DEVICE_ERROR;
	}
	system->con_stdout->output_string(
		system->con_stdout,L"EFI_NOALLOC_DIRECT_EBS_PASS: direct EBS requested a refreshed map key\r\n"
	);
	return EFI_SUCCESS;
}

static void efiapi before_exit_notify(efi_event event,void*context){
	uint64_t count=0;
	uint8_t value=1;
	(void)event;
	(void)context;
	before_exit_variable_status=exit_runtime->set_var(L"BeforeExitWrite",&before_exit_variable_guid,
		EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),&value);
	before_exit_alloc_status=exit_boot->alloc_pool(efi_loader_data,64,&before_exit_pool);
	before_exit_status=exit_boot->get_next_mono_count(&count);
}

static void efiapi exit_notify(efi_event event,void*context){
	(void)event;
	(void)context;
	exit_notify_count++;
	exit_alloc_status=exit_boot->alloc_pool(efi_loader_data,EFI_EXIT_GROWTH_PAGES*4096,&exit_pool);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->runtime_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	system->con_stdout->output_string(system->con_stdout,L"EFI boot exit validation probe starting\r\n");
	efi_boot_services*boot=system->boot_services;
	efi_runtime_services*runtime=system->runtime_services;
	if(direct_ebs_noalloc_probe(image,system)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	efi_event before_exit_event=NULL;
	efi_event exit_event=NULL;
	exit_boot=boot;
	exit_runtime=runtime;
	before_exit_status=EFI_NOT_READY;
	before_exit_alloc_status=EFI_NOT_READY;
	before_exit_variable_status=EFI_NOT_READY;
	after_exit_variable_status=EFI_NOT_READY;
	exit_notify_count=0;
	exit_alloc_status=EFI_NOT_READY;
	exit_pool=NULL;
	before_exit_pool=NULL;
	if(boot->create_event_ex(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,before_exit_notify,NULL,
		&before_exit_group,&before_exit_event)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if(boot->create_event_ex(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,exit_notify,NULL,
		&exit_group,&exit_event)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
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
	/* The callback's pool allocation changes the prepared physical map. */
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: capture map\r\n");
	size=capacity;
	status=boot->get_mem_map(&size,map,&key,&stride,&version);
	if(status!=EFI_SUCCESS)return status;
	system->con_stdout->output_string(system->con_stdout,L"EFI probe: retry EBS\r\n");
	if(boot->exit_boot_services(image,key)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	bool probe_failed=false;
	if(before_exit_variable_status!=EFI_SUCCESS){
		char16*message=L"EFI probe: Before callback variable write failed\r\n";
		if(before_exit_variable_status==EFI_WRITE_PROTECTED)message=L"EFI probe: Before callback ran after variables froze\r\n";
		else if(before_exit_variable_status==EFI_NOT_READY)message=L"EFI probe: Before callback did not run\r\n";
		system->con_stdout->output_string(system->con_stdout,message);
		probe_failed=true;
	}
	if(exit_notify_count){
		system->con_stdout->output_string(system->con_stdout,L"EFI probe: Exit callback ran before commit\r\n");
		probe_failed=true;
	}
	if(!probe_failed)system->con_stdout->output_string(system->con_stdout,L"EFI probe: Exit callback staged after Before commit\r\n");
	if(before_exit_status!=EFI_SUCCESS){
		char16*message=L"EFI probe: monotonic callback failed\r\n";
		if(before_exit_status==EFI_UNSUPPORTED)message=L"EFI probe: callback unsupported\r\n";
		else if(before_exit_status==EFI_NOT_READY)message=L"EFI probe: callback not ready\r\n";
		else if(before_exit_status==EFI_ABORTED)message=L"EFI probe: callback aborted\r\n";
		system->con_stdout->output_string(system->con_stdout,message);
		probe_failed=true;
	}
	if(before_exit_variable_status!=EFI_SUCCESS)probe_failed=true;
	if(before_exit_alloc_status!=EFI_SUCCESS||!before_exit_pool)probe_failed=true;
	if(!probe_failed)system->con_stdout->output_string(system->con_stdout,L"EFI probe: monotonic callback passed\r\n");
	uint8_t after_value=2;
	after_exit_variable_status=runtime->set_var(L"BeforeExitWrite",&before_exit_variable_guid,
		EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(after_value),&after_value);
	if(after_exit_variable_status!=EFI_SUCCESS)probe_failed=true;
	if(before_exit_pool){
		status=boot->free_pool(before_exit_pool);
		before_exit_pool=NULL;
		if(status!=EFI_SUCCESS)return status;
	}
	if(exit_pool){
		status=boot->free_pool(exit_pool);
		exit_pool=NULL;
		if(status!=EFI_SUCCESS)return status;
	}
	status=boot->free_pool(map);
	if(status!=EFI_SUCCESS)return status;
	if(boot->exit_boot_services(image,0)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	/* Ordinary console/time polling after a failed boot exit must not evict
	 * its dedicated diagnostic stages. These are actual guest SVC calls. */
	system->con_stdout->output_string(system->con_stdout,L"EFI boot exit cancellation complete, service polling starting\r\n");
	for(unsigned i=0;i<EFI_EXIT_TRACE_SERVICE_FLOOD;i++){
		if(boot->stall(0)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	}
	if(probe_failed)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI boot exit validation and cancellation probe passed\r\n");
}
