/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>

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
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	efi_boot_services*boot=system->boot_services;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||
	   !loaded||!loaded->load_options||loaded->load_options_size<2*sizeof(char16))return EFI_INVALID_PARAMETER;
	char16 expected=*(char16*)loaded->load_options;
	efi_event timer=NULL;
	efi_status status=boot->create_event(EVT_TIMER,TPL_APPLICATION,NULL,NULL,&timer);
	if(status!=EFI_SUCCESS)return status;
	status=boot->set_timer(timer,timer_relative,300000000);
	efi_event events[]={system->con_stdin->wait_for_key,timer};
	uintn_t index=(uintn_t)-1;
	if(status==EFI_SUCCESS)status=boot->wait_for_event(2,events,&index);
	(void)boot->close_event(timer);
	if(status!=EFI_SUCCESS)return status;
	if(index!=0)return EFI_TIMEOUT;
	efi_input_key key={0};
	status=system->con_stdin->read_key_stroke(system->con_stdin,&key);
	if(expected==L'h')return status==EFI_DEVICE_ERROR?EFI_SUCCESS:EFI_ABORTED;
	return status==EFI_SUCCESS&&key.unicode_char==expected?EFI_SUCCESS:EFI_ABORTED;
}
