/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dispatch-contract.h"

#ifndef EFI_DISPATCH_FIXTURE_MODE
#define EFI_DISPATCH_FIXTURE_MODE DISPATCH_FIXTURE_PRODUCER
#endif

extern const uint8_t _binary_dispatch_driver_efi_start[],_binary_dispatch_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static dispatch_contract*contract;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid marker_guid=EFI_DISPATCH_PROTOCOL_GUID;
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

static bool valid(bool condition){
	if(condition)return true;
	failure_status=EFI_COMPROMISED_DATA;
	return false;
}

static bool producer(efi_handle image,bool fault){
	phase=L"producer loads a resident periodic driver with persistent callback data";
	if(!success(boot->alloc_pool(efi_bs_data,sizeof(*contract),(void**)&contract)))return false;
	memset(contract,0,sizeof(*contract));
	contract->signature=EFI_DISPATCH_CONTRACT_SIGNATURE;
	contract->system=system_table;
	contract->period_100ns=fault?EFI_DISPATCH_FAULT_PERIOD_100NS:EFI_DISPATCH_PERIOD_100NS;
	contract->fault_after=fault?EFI_DISPATCH_FAULT_CALLBACKS:0;
	contract->last_status=contract->self_unload_status=EFI_NOT_READY;
	uintn_t size=(uintn_t)(_binary_dispatch_driver_efi_end-_binary_dispatch_driver_efi_start);
	if(!success(boot->load_image(false,image,NULL,(void*)_binary_dispatch_driver_efi_start,size,&contract->image)))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!success(boot->handle_proto(contract->image,&loaded_guid,(void**)&loaded))||!valid(loaded!=NULL))return false;
	loaded->load_options=contract;
	loaded->load_options_size=sizeof(*contract);
	if(!success(boot->start_image(contract->image,NULL,NULL)))return false;
	dispatch_marker_protocol*marker=NULL;
	if(!success(boot->handle_proto(contract->image,&marker_guid,(void**)&marker)))return false;
	return valid(marker&&marker->signature==EFI_DISPATCH_CONTRACT_SIGNATURE&&marker->contract==contract&&
		marker->image==contract->image&&marker->event==contract->event);
}

static bool stop_driver(void){
	if(!contract||!contract->image)return true;
	if(contract->event&&!success(boot->set_timer(contract->event,timer_cancel,0)))return false;
	for(unsigned attempt=0;attempt<64;attempt++){
		efi_status status=boot->unload_image(contract->image);
		if(status==EFI_SUCCESS){
			contract->image=NULL;
			return true;
		}
		if(status!=EFI_ACCESS_DENIED)return success(status);
		if(!success(boot->stall(1000)))return false;
	}
	failure_status=EFI_TIMEOUT;
	return false;
}

static bool consumer(void){
	phase=L"consumer discovers the autonomous resident periodic driver";
	dispatch_marker_protocol*marker=NULL;
	if(!success(boot->locate_proto(&marker_guid,NULL,(void**)&marker)))return false;
	if(!valid(marker&&marker->signature==EFI_DISPATCH_CONTRACT_SIGNATURE&&marker->contract&&marker->image&&marker->event))return false;
	contract=marker->contract;
	if(!valid(contract->signature==EFI_DISPATCH_CONTRACT_SIGNATURE&&contract->system==system_table&&contract->image==marker->image&&
		contract->event==marker->event&&!contract->fault_after))return false;
	phase=L"consumer cancels the timer and safely unloads the driver";
	efi_event event=contract->event;
	if(!stop_driver())return false;
	if(!valid(contract->callback_calls>=EFI_DISPATCH_REQUIRED_CALLBACKS&&!contract->callback_errors&&
		contract->nested_calls==contract->callback_calls*EFI_DISPATCH_NESTED_CALLS&&contract->last_crc32==0xCBF43926U&&
		contract->last_status==EFI_SUCCESS&&contract->self_unload_status==EFI_ACCESS_DENIED&&!contract->event))return false;
	void*interface=NULL;
	if(boot->locate_proto(&marker_guid,NULL,&interface)!=EFI_NOT_FOUND){
		failure_status=EFI_COMPROMISED_DATA;
		return false;
	}
	if(boot->signal_event(event)!=EFI_INVALID_PARAMETER){
		failure_status=EFI_COMPROMISED_DATA;
		return false;
	}
	if(!success(boot->free_pool(contract)))return false;
	contract=NULL;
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
	system_table=system;
	boot=system->boot_services;
	const char16*passed=NULL;
	switch(EFI_DISPATCH_FIXTURE_MODE){
		case DISPATCH_FIXTURE_PRODUCER:
			if(!producer(image,false))goto failed;
			passed=L"EFI resident dispatch producer passed\r\n";
			break;
		case DISPATCH_FIXTURE_CONSUMER:
			if(!consumer())goto failed;
			passed=L"EFI resident dispatch consumer passed\r\n";
			break;
		case DISPATCH_FIXTURE_FAULT_PRODUCER:
			if(!producer(image,true))goto failed;
			passed=L"EFI resident dispatch fault producer passed\r\n";
			break;
	}
	return system->con_stdout->output_string(system->con_stdout,(char16*)passed);
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI resident dispatch probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; status ");
	output_hex(failure_status);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	if(contract&&stop_driver()){
		(void)boot->free_pool(contract);
		contract=NULL;
	}
	return EFI_COMPROMISED_DATA;
}
