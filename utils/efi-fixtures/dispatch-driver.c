/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dispatch-contract.h"

static efi_boot_services*boot;
static dispatch_contract*contract;
static dispatch_marker_protocol marker;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid marker_guid=EFI_DISPATCH_PROTOCOL_GUID;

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

static void failed(efi_status status){
	if(!contract)return;
	contract->last_status=status;
	contract->callback_errors++;
}

static void notify(efi_event event,void*context){
	if(context!=contract||!contract||event!=contract->event){
		failed(EFI_COMPROMISED_DATA);
		return;
	}
	void*buffer=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,9,&buffer);
	if(status!=EFI_SUCCESS){
		failed(status);
		return;
	}
	memcpy(buffer,"123456789",9);
	uint32_t crc=0;
	status=boot->calculate_crc32(buffer,9,&crc);
	efi_status released=boot->free_pool(buffer);
	if(status!=EFI_SUCCESS||released!=EFI_SUCCESS||crc!=0xCBF43926U){
		failed(status!=EFI_SUCCESS?status:released!=EFI_SUCCESS?released:EFI_CRC_ERROR);
		return;
	}
	contract->self_unload_status=boot->unload_image(contract->image);
	if(contract->self_unload_status!=EFI_ACCESS_DENIED){
		failed(EFI_COMPROMISED_DATA);
		return;
	}
	contract->nested_calls+=EFI_DISPATCH_NESTED_CALLS;
	contract->last_crc32=crc;
	contract->last_status=EFI_SUCCESS;
	unsigned calls=contract->callback_calls+1;
	__atomic_store_n(&contract->callback_calls,calls,__ATOMIC_RELEASE);
	if(contract->fault_after&&calls>=contract->fault_after)
		__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");
}

static efi_status unload(efi_handle image){
	if(!contract||image!=contract->image)return EFI_INVALID_PARAMETER;
	efi_status status=boot->close_event(contract->event);
	if(status!=EFI_SUCCESS)return status;
	contract->event=NULL;
	return boot->uninstall_proto_interface(contract->marker,&marker_guid,&marker);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	if(loaded->load_options_size!=sizeof(*contract)||!loaded->load_options)return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	if(contract->signature!=EFI_DISPATCH_CONTRACT_SIGNATURE||contract->system!=system||!contract->period_100ns)
		return EFI_COMPROMISED_DATA;
	if(loaded->image_code_type!=efi_bs_code||loaded->image_data_type!=efi_bs_data)return EFI_COMPROMISED_DATA;
	contract->image=image;
	efi_status status=boot->create_event(EVT_TIMER|EVT_NOTIFY_SIGNAL,TPL_CALLBACK,notify,contract,&contract->event);
	if(status!=EFI_SUCCESS)return status;
	marker=(dispatch_marker_protocol){
		.signature=EFI_DISPATCH_CONTRACT_SIGNATURE,
		.contract=contract,
		.image=image,
		.event=contract->event,
	};
	contract->marker=image;
	status=boot->install_proto_interface(&contract->marker,&marker_guid,efi_native_interface,&marker);
	if(status!=EFI_SUCCESS){
		(void)boot->close_event(contract->event);
		contract->event=NULL;
		return status;
	}
	loaded->unload=unload;
	status=boot->set_timer(contract->event,timer_periodic,contract->period_100ns);
	if(status!=EFI_SUCCESS){
		(void)unload(image);
		loaded->unload=NULL;
		return status;
	}
	return EFI_SUCCESS;
}
