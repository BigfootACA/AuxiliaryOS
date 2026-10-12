/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-concurrent.h"

#ifndef EFI_BINDING_CONCURRENT_MODE
#define EFI_BINDING_CONCURRENT_MODE BINDING_CONCURRENT_HOLDER
#endif

extern const uint8_t _binary_binding_driver_efi_start[],_binary_binding_driver_efi_end[];

static efi_boot_services*boot;
static efi_system_table*system_table;
static binding_concurrent_contract*contract;
static const efi_guid marker_guid=EFI_BINDING_CONCURRENT_PROTOCOL_GUID;
static const efi_guid root_guid=EFI_BINDING_ROOT_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const char16*phase=L"initialization";
static efi_status failure_status=EFI_COMPROMISED_DATA;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static bool success(efi_status status){
	if(status==EFI_SUCCESS)return true;
	failure_status=status;
	return false;
}

static bool holder_cleanup(void){
	if(contract->controller){
		if(!success(boot->disconnect_controller(contract->controller,NULL,NULL)))return false;
		if(!success(boot->uninstall_proto_interface(contract->controller,&root_guid,&contract->root)))return false;
		contract->controller=NULL;
	}
	if(contract->marker){
		if(!success(boot->uninstall_proto_interface(contract->marker,&marker_guid,contract)))return false;
		contract->marker=NULL;
	}
	if(contract->driver.image){
		if(!success(boot->unload_image(contract->driver.image)))return false;
		contract->driver.image=NULL;
	}
	if(contract->gate&&!success(boot->close_event(contract->gate)))return false;
	if(contract->finish&&!success(boot->close_event(contract->finish)))return false;
	if(!success(boot->free_pool(contract)))return false;
	contract=NULL;
	return true;
}

static bool holder(efi_handle image){
	phase=L"holder allocates persistent controller and synchronization events";
	if(!success(boot->alloc_pool(efi_bs_data,sizeof(*contract),(void**)&contract)))return false;
	memset(contract,0,sizeof(*contract));
	contract->signature=EFI_BINDING_FIXTURE_SIGNATURE;
	contract->shared.signature=EFI_BINDING_FIXTURE_SIGNATURE;
	contract->root.signature=EFI_BINDING_FIXTURE_SIGNATURE;
	contract->holder_status=contract->peer_status=EFI_NOT_READY;
	if(!success(boot->create_event(0,0,NULL,NULL,&contract->gate))||!success(boot->create_event(0,0,NULL,NULL,&contract->finish)))return false;
	if(!success(boot->install_proto_interface(&contract->controller,&root_guid,efi_native_interface,&contract->root)))return false;
	contract->shared.root=contract->controller;
	contract->root.controller=contract->controller;
	contract->driver=(binding_driver_config){
		.signature=EFI_BINDING_FIXTURE_SIGNATURE,
		.shared=&contract->shared,
		.id=BINDING_HIGH,
		.role=BINDING_BUS_DRIVER,
		.version=BINDING_VERSION_HIGH,
		.enabled=true,
		.concurrent=contract,
	};
	uintn_t size=(uintn_t)(_binary_binding_driver_efi_end-_binary_binding_driver_efi_start);
	if(!success(boot->load_image(false,image,NULL,(void*)_binary_binding_driver_efi_start,size,&contract->driver.image)))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!success(boot->handle_proto(contract->driver.image,&loaded_guid,(void**)&loaded))||!loaded)return false;
	loaded->load_options=&contract->driver;
	loaded->load_options_size=sizeof(contract->driver);
	if(!success(boot->start_image(contract->driver.image,NULL,NULL)))return false;
	if(!success(boot->install_proto_interface(&contract->marker,&marker_guid,efi_native_interface,contract)))return false;
	phase=L"holder keeps the controller transaction reserved during blocked Supported";
	efi_status status=boot->connect_controller(contract->controller,NULL,NULL,false);
	__atomic_store_n(&contract->holder_status,status,__ATOMIC_RELEASE);
	if(!success(contract->holder_status))return false;
	phase=L"holder waits for kernel completion after peer transaction";
	efi_event event=contract->finish;
	uintn_t index=1;
	if(!success(boot->wait_for_event(1,&event,&index)))return false;
	if(index||!contract->peer_finished||contract->peer_status!=EFI_NOT_FOUND||contract->support_calls!=2||contract->shared.failed)return false;
	phase=L"holder releases all controller, driver, event and pool resources";
	return holder_cleanup();
}

static bool peer(void){
	phase=L"peer discovers the holder's reserved controller";
	if(!success(boot->locate_proto(&marker_guid,NULL,(void**)&contract)))return false;
	if(!contract||contract->signature!=EFI_BINDING_FIXTURE_SIGNATURE||!contract->supported_entered)return false;
	phase=L"peer serializes ConnectController with the blocked holder";
	contract->peer_status=boot->connect_controller(contract->controller,NULL,NULL,false);
	__atomic_store_n(&contract->peer_finished,true,__ATOMIC_RELEASE);
	if(contract->peer_status!=EFI_NOT_FOUND){
		failure_status=contract->peer_status;
		return false;
	}
	return true;
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)system_table->con_stdout->output_string(system_table->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	system_table=system;
	const char16*passed;
	if(EFI_BINDING_CONCURRENT_MODE==BINDING_CONCURRENT_HOLDER){
		if(!holder(image))goto failed;
		passed=L"EFI concurrent binding holder passed\r\n";
	}else{
		if(!peer())goto failed;
		passed=L"EFI concurrent binding peer passed\r\n";
	}
	return system->con_stdout->output_string(system->con_stdout,(char16*)passed);
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI concurrent binding probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; status ");
	output_hex(failure_status);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	if(EFI_BINDING_CONCURRENT_MODE==BINDING_CONCURRENT_HOLDER&&contract)(void)holder_cleanup();
	return EFI_COMPROMISED_DATA;
}
