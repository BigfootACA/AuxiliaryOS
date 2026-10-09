/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"discovery-contract.h"

static const efi_guid marker_guid=EFI_DISCOVERY_PROTOCOL_GUID;
static const efi_guid filesystem_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;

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

static void output_hex(efi_system_table*system,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)system->con_stdout->output_string(system->con_stdout,text);
}

static efi_status unload_driver(efi_boot_services*boot,discovery_contract*contract){
	for(unsigned attempt=0;attempt<64;attempt++){
		efi_status status=boot->unload_image(contract->image);
		if(status==EFI_SUCCESS){
			contract->image=NULL;
			return status;
		}
		if(status!=EFI_ACCESS_DENIED)return status;
		if((status=boot->stall(1000))!=EFI_SUCCESS)return status;
	}
	return EFI_TIMEOUT;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	discovery_marker_protocol*marker=NULL;
	efi_status status=boot->locate_proto(&marker_guid,NULL,(void**)&marker);
	if(status!=EFI_SUCCESS)return status;
	if(!marker||marker->signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE||!marker->contract||!marker->image||!marker->event)
		return EFI_COMPROMISED_DATA;
	discovery_contract*contract=marker->contract;
	if(contract->signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE||contract->system!=system||contract->image!=marker->image||
		contract->notify_event!=marker->event)return EFI_COMPROMISED_DATA;
	efi_event event=contract->notify_event;
	void*registration=contract->registration;
	/* The unload pin excludes running callbacks before its hook closes registration. */
	status=unload_driver(boot,contract);
	if(status!=EFI_SUCCESS)goto failed;
	unsigned observed=__atomic_load_n(&contract->observed_volumes,__ATOMIC_ACQUIRE);
	if(!contract->wanted_volumes||observed<contract->wanted_volumes||!contract->callback_events||!contract->notified_handles||
		!contract->last_device||contract->callback_errors||contract->last_status!=EFI_SUCCESS||contract->state!=DISCOVERY_CLOSED||
		contract->notify_event||contract->registration){
		status=EFI_COMPROMISED_DATA;
		goto failed;
	}
	uintn_t size=sizeof(efi_handle);
	efi_handle handle=NULL;
	status=boot->locate_handle(search_by_register_notify,&filesystem_guid,registration,&size,&handle);
	if(status!=EFI_INVALID_PARAMETER){
		status=EFI_COMPROMISED_DATA;
		goto failed;
	}
	void*interface=NULL;
	if(boot->locate_proto(&marker_guid,NULL,&interface)!=EFI_NOT_FOUND||boot->signal_event(event)!=EFI_INVALID_PARAMETER){
		status=EFI_COMPROMISED_DATA;
		goto failed;
	}
	status=boot->free_pool(contract);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI discovery consumer passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI discovery consumer failed: status ");
	output_hex(system,status);
	(void)system->con_stdout->output_string(system->con_stdout,L" observed ");
	output_hex(system,contract->observed_volumes);
	(void)system->con_stdout->output_string(system->con_stdout,L" wanted ");
	output_hex(system,contract->wanted_volumes);
	(void)system->con_stdout->output_string(system->con_stdout,L" errors ");
	output_hex(system,contract->callback_errors);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	if(!contract->image||unload_driver(boot,contract)==EFI_SUCCESS)(void)boot->free_pool(contract);
	return status;
}
