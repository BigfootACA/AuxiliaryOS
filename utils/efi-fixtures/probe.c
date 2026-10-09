/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/simple_filesystem.h>
#include<kernel/firmware/smbios.h>

static const char16*volatile message=L"EFI native service probe passed\r\n";
static efi_allocate_pool original_allocate;
static volatile unsigned hooked;

#define EFI_MAP_PROBE_RESIZE_LIMIT 8U
#define EFI_MAP_PROBE_EXTRA_DESCRIPTORS 256U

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

static bool guid_equal(const efi_guid*left,const efi_guid*right){
	const uint8_t*a=(const void*)left,*b=(const void*)right;
	for(size_t i=0;i<sizeof(*left);i++)if(a[i]!=b[i])return false;
	return true;
}

static efi_status probe_failure(efi_system_table*system,const char16*phase,efi_status status){
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI native service probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return status;
}

static efi_status device_failure(efi_system_table*system,const char16*phase){
	return probe_failure(system,phase,EFI_DEVICE_ERROR);
}

static efi_status compromised_failure(efi_system_table*system,const char16*phase){
	return probe_failure(system,phase,EFI_COMPROMISED_DATA);
}

static void probe_value(efi_system_table*system,const char16*name,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[i+2]=digits[(value>>((15-i)*4))&15];
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)name);
	(void)system->con_stdout->output_string(system->con_stdout,text);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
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
	const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_device_path_protocol*path=NULL;
	if(!loaded->file_path||boot->handle_proto(handle,&path_guid,(void**)&path)!=EFI_SUCCESS||!path)return EFI_NOT_FOUND;
	if(loaded->device_handle){
		if(loaded->file_path->type!=MEDIA_DEVICE_PATH||loaded->file_path->sub_type!=MEDIA_FILEPATH_DP)
			return compromised_failure(system,L"LoadedFilePath");
		const efi_guid sfs_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
		void*filesystem=NULL;
		if(boot->handle_proto(loaded->device_handle,&sfs_guid,&filesystem)!=EFI_SUCCESS||!filesystem)return EFI_NOT_FOUND;
	}else if(path!=loaded->file_path||path->type!=HARDWARE_DEVICE_PATH||path->sub_type!=HW_MEMMAP_DP||path->length!=sizeof(memmap_device_path))
		return compromised_failure(system,L"AnonymousFilePath");
#if defined(EFI_PROBE_ARGS)
	const char16 expected[]=L"one \"two words\" \u540d\u79f0 \"\"";
	if(loaded->load_options_size!=sizeof(expected)||!loaded->load_options)return compromised_failure(system,L"LoadOptionsSize");
	const char16*actual=loaded->load_options;
	for(size_t i=0;i<sizeof(expected)/sizeof(char16);i++)if(actual[i]!=expected[i])return compromised_failure(system,L"LoadOptionsContent");
#endif
	const efi_guid custom_protocol={0x91013825,0x55AD,0x4021,{0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87}};
	efi_handle custom_handle=NULL;
	uint64_t interfaces[2]={123,456};
	void*interface=NULL;
	efi_event notification_event=NULL;
	void*registration=NULL;
	efi_handle notified_handle=NULL;
	uintn_t notified_size=0;
	if(boot->create_event(0,0,NULL,NULL,&notification_event)!=EFI_SUCCESS)return device_failure(system,L"CreateEvent");
	if(boot->register_proto_notify(&custom_protocol,notification_event,&registration)!=EFI_SUCCESS)return device_failure(system,L"RegisterProtocolNotify");
	if(boot->check_event(notification_event)!=EFI_NOT_READY)return compromised_failure(system,L"InitialEventState");
	if(boot->install_proto_interface(&custom_handle,&custom_protocol,efi_native_interface,&interfaces[0])!=EFI_SUCCESS)
		return device_failure(system,L"InstallProtocol");
	if(boot->check_event(notification_event)!=EFI_SUCCESS)return compromised_failure(system,L"InstalledEventState");
	if(boot->locate_handle(search_by_register_notify,NULL,registration,&notified_size,NULL)!=EFI_BUFFER_TOO_SMALL||
		notified_size!=sizeof(notified_handle))return compromised_failure(system,L"NotifiedHandleSize");
	if(boot->locate_handle(search_by_register_notify,NULL,registration,&notified_size,(void*)1)!=EFI_INVALID_PARAMETER)
		return compromised_failure(system,L"InvalidHandleBuffer");
	if(boot->locate_handle(search_by_register_notify,NULL,registration,&notified_size,&notified_handle)!=EFI_SUCCESS||
		notified_handle!=custom_handle)return compromised_failure(system,L"NotifiedHandleValue");
	if(boot->locate_proto(&custom_protocol,registration,&interface)!=EFI_NOT_FOUND)return compromised_failure(system,L"ConsumedNotification");
	if(boot->install_proto_interface(&custom_handle,&custom_protocol,efi_native_interface,&interfaces[1])!=EFI_INVALID_PARAMETER)
		return compromised_failure(system,L"DuplicateProtocol");
	if(boot->handle_proto(custom_handle,&custom_protocol,&interface)!=EFI_SUCCESS||interface!=&interfaces[0])
		return compromised_failure(system,L"InstalledHandleProtocol");
	if(boot->locate_proto(&custom_protocol,NULL,&interface)!=EFI_SUCCESS||interface!=&interfaces[0])
		return compromised_failure(system,L"InstalledLocateProtocol");
	if(boot->reinstall_proto_interface(custom_handle,&custom_protocol,&interfaces[0],&interfaces[1])!=EFI_SUCCESS)
		return device_failure(system,L"ReinstallProtocol");
	if(boot->check_event(notification_event)!=EFI_SUCCESS)return compromised_failure(system,L"ReinstalledEventState");
	if(boot->locate_proto(&custom_protocol,registration,&interface)!=EFI_SUCCESS||interface!=&interfaces[1])
		return compromised_failure(system,L"ReinstalledLocateProtocol");
	if(boot->handle_proto(custom_handle,&custom_protocol,&interface)!=EFI_SUCCESS||interface!=&interfaces[1])
		return compromised_failure(system,L"ReinstalledHandleProtocol");
	uintn_t handles_count=0;
	efi_handle*handles=NULL;
	if(boot->locate_handle_buffer(search_by_protocol,&custom_protocol,NULL,&handles_count,&handles)!=EFI_SUCCESS||handles_count!=1)return EFI_NOT_FOUND;
	if(handles[0]!=custom_handle||boot->free_pool(handles)!=EFI_SUCCESS)return compromised_failure(system,L"ProtocolHandleBuffer");
	void*existing_registration=NULL;
	if(boot->register_proto_notify(&custom_protocol,notification_event,&existing_registration)!=EFI_SUCCESS)
		return device_failure(system,L"RegisterExistingProtocol");
	efi_status existing_status=boot->locate_handle_buffer(search_by_register_notify,NULL,existing_registration,&handles_count,&handles);
	if(existing_status!=EFI_SUCCESS){
		probe_value(system,L"ExistingNotificationStatus=",existing_status);
		return compromised_failure(system,L"ExistingNotificationHandles");
	}
	if(handles_count!=1||handles[0]!=custom_handle){
		probe_value(system,L"ExistingNotificationCount=",handles_count);
		if(handles&&handles_count)probe_value(system,L"ExistingNotificationHandle=",(uintn_t)handles[0]);
		probe_value(system,L"ExpectedNotificationHandle=",(uintn_t)custom_handle);
		return compromised_failure(system,L"ExistingNotificationHandles");
	}
	if(boot->free_pool(handles)!=EFI_SUCCESS)return compromised_failure(system,L"FreeExistingHandleBuffer");
	if(boot->free_pool(registration)!=EFI_INVALID_PARAMETER||
		boot->free_pages((efi_address){.ptr=registration},1)!=EFI_NOT_FOUND)return compromised_failure(system,L"ProtectNotificationRegistration");
	if(boot->close_event(notification_event)!=EFI_SUCCESS)return device_failure(system,L"CloseEvent");
	if(boot->locate_proto(&custom_protocol,registration,&interface)!=EFI_INVALID_PARAMETER)return compromised_failure(system,L"ClosedNotification");
	if(boot->uninstall_proto_interface(custom_handle,&custom_protocol,&interfaces[1])!=EFI_SUCCESS)return device_failure(system,L"UninstallProtocol");
	if(boot->locate_proto(&custom_protocol,NULL,&interface)!=EFI_NOT_FOUND)return compromised_failure(system,L"UninstalledProtocol");
	if(boot->free_pages((efi_address){.ptr=system},1)!=EFI_NOT_FOUND)return compromised_failure(system,L"ProtectSystemTablePages");
	if(boot->free_pool(system)!=EFI_INVALID_PARAMETER)return compromised_failure(system,L"ProtectSystemTablePool");
	original_allocate=boot->alloc_pool;
	boot->alloc_pool=allocation_hook;
	if(boot->alloc_pool(efi_bs_data,64,&pool)!=EFI_SUCCESS||!pool||hooked!=1)return EFI_OUT_OF_RESOURCES;
	boot->alloc_pool=original_allocate;
	boot->set_mem(pool,64,0x5A);
	for(size_t i=0;i<64;i++)if(((uint8_t*)pool)[i]!=0x5A)return compromised_failure(system,L"SetMemoryContent");
	if(boot->free_pool((uint8_t*)pool+1)!=EFI_INVALID_PARAMETER)return compromised_failure(system,L"FreeInteriorPool");
	if(boot->free_pages((efi_address){.ptr=pool},1)!=EFI_NOT_FOUND)return compromised_failure(system,L"ProtectPoolPages");
	if(boot->free_pool(pool)!=EFI_SUCCESS)return device_failure(system,L"FreePool");
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,3,&pages)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(boot->free_pages((efi_address){.uintn=pages.uintn+4096},1)!=EFI_SUCCESS)return device_failure(system,L"FreePagesMiddle");
	if(boot->free_pages(pages,3)!=EFI_NOT_FOUND)return compromised_failure(system,L"ProtectPartiallyFreedPages");
	if(boot->free_pages(pages,1)!=EFI_SUCCESS||boot->free_pages((efi_address){.uintn=pages.uintn+8192},1)!=EFI_SUCCESS)
		return device_failure(system,L"FreePagesRemainder");
	if(boot->calculate_crc32("123456789",9,&crc)!=EFI_SUCCESS||crc!=0xCBF43926U)return EFI_CRC_ERROR;
	if(system->con_stdout->query_mode(system->con_stdout,0,&columns,&rows)!=EFI_SUCCESS||columns!=80||rows!=25)
		return device_failure(system,L"QueryMode");
	if(boot->get_mem_map(&map_size,NULL,&key,&desc_size,&version)!=EFI_BUFFER_TOO_SMALL)return compromised_failure(system,L"MemoryMapSize");
	if(!map_size||desc_size<sizeof(efi_memory_descriptor)||version!=1)return compromised_failure(system,L"MemoryMapFormat");
	void*map_buffer=NULL;
	if(desc_size>UINTPTR_MAX/EFI_MAP_PROBE_EXTRA_DESCRIPTORS||map_size>UINTPTR_MAX-desc_size*EFI_MAP_PROBE_EXTRA_DESCRIPTORS)
		return compromised_failure(system,L"MemoryMapCapacityOverflow");
	uintn_t map_capacity=map_size+desc_size*EFI_MAP_PROBE_EXTRA_DESCRIPTORS;
	if(original_allocate(efi_bs_data,map_capacity,&map_buffer)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	map_size=map_capacity;
	if(boot->get_mem_map(&map_size,map_buffer,&key,&desc_size,&version)!=EFI_SUCCESS)return device_failure(system,L"GetMemoryMapBuffer");
	uint64_t end=0;
	bool image_code=false,table_data=false,buffer_type=false;
	for(size_t at=0;at<map_size;at+=desc_size){
		efi_memory_descriptor*descriptor=(void*)((uint8_t*)map_buffer+at);
		uint64_t start=descriptor->physical_start.uintn;
		if(!descriptor->pages||start<end)return compromised_failure(system,L"MemoryMapOrder");
		end=start+descriptor->pages*4096;
		if((uintn_t)loaded->image_base>=start&&(uintn_t)loaded->image_base<end)image_code=true;
		if((uintn_t)system>=start&&(uintn_t)system<end)table_data=descriptor->type==efi_rs_data;
		if((uintn_t)map_buffer>=start&&(uintn_t)map_buffer<end)buffer_type=descriptor->type==efi_bs_data;
	}
	if(!image_code||!table_data||!buffer_type)return compromised_failure(system,L"MemoryMapTypes");
	uintn_t first_key=key;
	map_size=map_capacity;
	efi_status map_status=EFI_NOT_READY;
	for(unsigned attempt=0;attempt<EFI_MAP_PROBE_RESIZE_LIMIT;attempt++){
		map_size=map_capacity;
		map_status=boot->get_mem_map(&map_size,map_buffer,&key,&desc_size,&version);
		if(map_status!=EFI_BUFFER_TOO_SMALL)break;
		if(desc_size>UINTPTR_MAX/EFI_MAP_PROBE_EXTRA_DESCRIPTORS||map_size>UINTPTR_MAX-desc_size*EFI_MAP_PROBE_EXTRA_DESCRIPTORS)
			return compromised_failure(system,L"MemoryMapCapacityOverflow");
		if(boot->free_pool(map_buffer)!=EFI_SUCCESS)return device_failure(system,L"FreeGrowingMapBuffer");
		map_buffer=NULL;
		map_capacity=map_size+desc_size*EFI_MAP_PROBE_EXTRA_DESCRIPTORS;
		if(original_allocate(efi_bs_data,map_capacity,&map_buffer)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	}
	if(map_status!=EFI_SUCCESS||key<first_key){
		probe_value(system,L"MemoryMapRequeryStatus=",map_status);
		probe_value(system,L"MemoryMapFirstKey=",first_key);
		probe_value(system,L"MemoryMapNextKey=",key);
		return compromised_failure(system,L"MemoryMapRequery");
	}
	if(boot->free_pool(map_buffer)!=EFI_SUCCESS)return device_failure(system,L"FreeMemoryMapBuffer");
	const efi_guid fdt_guid={0xB1B621D5,0xF19C,0x41A5,{0x83,0x0B,0xD9,0x15,0x2C,0x69,0xAA,0xE0}};
	const efi_guid smbios_guid={0xF2FD1544,0x9794,0x4A2C,{0x99,0x2E,0xE5,0xBB,0xCF,0x20,0xE3,0x94}};
	const efi_guid custom_guid={0xAF235521,0x1765,0x4559,{0x90,0x42,0xA1,0xA2,0xA3,0xA4,0xA5,0xA6}};
	bool fdt=false,smbios=false;
	for(size_t i=0;i<system->entries;i++){
		efi_configuration_table*table=&system->cfg_table[i];
		if(guid_equal(&table->guid,&fdt_guid)){
			uint8_t*header=table->table;
			fdt=header&&header[0]==0xD0&&header[1]==0x0D&&header[2]==0xFE&&header[3]==0xED;
		}
		if(guid_equal(&table->guid,&smbios_guid)){
			smbios3_entry*entry=table->table;
			uint8_t sum=0;
			if(!entry||entry->length<24||!entry->address)return compromised_failure(system,L"SMBIOSHeader");
			for(size_t j=0;j<entry->length;j++)sum+=((uint8_t*)entry)[j];
			smbios=!sum&&entry->anchor[0]=='_'&&entry->anchor[3]=='3';
		}
	}
	if(!fdt||!smbios)return EFI_NOT_FOUND;
	uintn_t initial=system->entries;
	if(boot->install_cfg_table(&custom_guid,loaded)!=EFI_SUCCESS||system->entries!=initial+1)return compromised_failure(system,L"InstallConfigTable");
	if(boot->install_cfg_table(&custom_guid,system)!=EFI_SUCCESS||system->entries!=initial+1)return compromised_failure(system,L"ReplaceConfigTable");
	if(boot->install_cfg_table(&custom_guid,NULL)!=EFI_SUCCESS||system->entries!=initial)return compromised_failure(system,L"RemoveConfigTable");
	if(boot->install_cfg_table(&custom_guid,NULL)!=EFI_NOT_FOUND)return compromised_failure(system,L"AbsentConfigTable");
	efi_system_table system_copy=*system;
	system_copy.header.crc32=0;
	if(checksum(&system_copy,sizeof(system_copy))!=system->header.crc32)return EFI_CRC_ERROR;
	return system->con_stdout->output_string(system->con_stdout,(char16*)message);
#endif
}
