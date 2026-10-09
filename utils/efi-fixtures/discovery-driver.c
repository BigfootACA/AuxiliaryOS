/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"discovery-contract.h"

static efi_boot_services*boot;
static discovery_contract*contract;
static discovery_marker_protocol marker;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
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

static void failed(efi_status status){
	if(!contract)return;
	contract->last_status=status;
	contract->state=DISCOVERY_ERROR;
	contract->callback_errors++;
}

static bool inspect(efi_handle handle){
	efi_simple_file_system_protocol*filesystem=NULL;
	efi_status status=boot->handle_proto(handle,&filesystem_guid,(void**)&filesystem);
	if(status!=EFI_SUCCESS||!filesystem){
		failed(status==EFI_SUCCESS?EFI_COMPROMISED_DATA:status);
		return false;
	}
	efi_file_protocol*root=NULL,*file=NULL;
	status=filesystem->open_volume(filesystem,&root);
	if(status!=EFI_SUCCESS||!root){
		failed(status==EFI_SUCCESS?EFI_COMPROMISED_DATA:status);
		return false;
	}
	status=root->open(root,&file,EFI_DISCOVERY_MARKER_NAME,EFI_FILE_MODE_READ,0);
	if(status==EFI_NOT_FOUND){
		status=root->close(root);
		if(status!=EFI_SUCCESS){
			failed(status);
			return false;
		}
		contract->ignored_volumes++;
		return true;
	}
	if(status!=EFI_SUCCESS||!file){
		(void)root->close(root);
		failed(status==EFI_SUCCESS?EFI_COMPROMISED_DATA:status);
		return false;
	}
	char data[sizeof(EFI_DISCOVERY_MARKER_DATA)]={0};
	uintn_t size=sizeof(data);
	status=file->read(file,&size,data);
	efi_status file_closed=file->close(file),root_closed=root->close(root);
	if(status!=EFI_SUCCESS||file_closed!=EFI_SUCCESS||root_closed!=EFI_SUCCESS){
		failed(status!=EFI_SUCCESS?status:file_closed!=EFI_SUCCESS?file_closed:root_closed);
		return false;
	}
	static const char expected[]=EFI_DISCOVERY_MARKER_DATA;
	if(size!=sizeof(expected)){
		failed(EFI_COMPROMISED_DATA);
		return false;
	}
	for(size_t i=0;i<sizeof(expected);i++)if(data[i]!=expected[i]){
		failed(EFI_COMPROMISED_DATA);
		return false;
	}
	contract->marked_events++;
	for(unsigned i=0;i<contract->observed_volumes;i++)if(contract->seen_devices[i]==handle)return true;
	unsigned observed=contract->observed_volumes;
	if(observed>=EFI_DISCOVERY_DEVICE_LIMIT){
		failed(EFI_OUT_OF_RESOURCES);
		return false;
	}
	contract->seen_devices[observed]=handle;
	contract->last_device=handle;
	contract->last_status=EFI_SUCCESS;
	if(!contract->callback_errors)contract->state=DISCOVERY_OBSERVED;
	__atomic_store_n(&contract->observed_volumes,observed+1,__ATOMIC_RELEASE);
	return true;
}

static void notify(efi_event event,void*context){
	if(context!=contract||!contract||event!=contract->notify_event){
		failed(EFI_COMPROMISED_DATA);
		return;
	}
	contract->callback_events++;
	for(unsigned i=0;i<EFI_DISCOVERY_CURSOR_LIMIT;i++){
		efi_handle handle=NULL;
		uintn_t size=sizeof(handle);
		efi_status status=boot->locate_handle(search_by_register_notify,NULL,contract->registration,&size,&handle);
		if(status==EFI_NOT_FOUND)return;
		if(status!=EFI_SUCCESS||size!=sizeof(handle)||!handle){
			failed(status==EFI_SUCCESS?EFI_COMPROMISED_DATA:status);
			return;
		}
		contract->notified_handles++;
		if(!inspect(handle))return;
	}
	failed(EFI_COMPROMISED_DATA);
}

static efi_status unload(efi_handle image){
	if(!contract||image!=contract->image)return EFI_INVALID_PARAMETER;
	efi_status status=boot->close_event(contract->notify_event);
	if(status!=EFI_SUCCESS)return status;
	contract->notify_event=NULL;
	contract->registration=NULL;
	if(!contract->callback_errors)contract->state=DISCOVERY_CLOSED;
	return boot->uninstall_proto_interface(contract->marker,&marker_guid,&marker);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	if(loaded->load_options_size!=sizeof(*contract)||!loaded->load_options)return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	if(contract->signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE||contract->system!=system)return EFI_COMPROMISED_DATA;
	if(loaded->image_code_type!=efi_bs_code||loaded->image_data_type!=efi_bs_data)return EFI_COMPROMISED_DATA;
	contract->image=image;
	efi_status status=boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,notify,contract,&contract->notify_event);
	if(status!=EFI_SUCCESS)return status;
	status=boot->register_proto_notify(&filesystem_guid,contract->notify_event,&contract->registration);
	if(status!=EFI_SUCCESS){
		(void)boot->close_event(contract->notify_event);
		contract->notify_event=NULL;
		return status;
	}
	marker=(discovery_marker_protocol){
		.signature=EFI_DISCOVERY_CONTRACT_SIGNATURE,
		.contract=contract,
		.image=image,
		.event=contract->notify_event,
	};
	contract->marker=image;
	status=boot->install_proto_interface(&contract->marker,&marker_guid,efi_native_interface,&marker);
	if(status!=EFI_SUCCESS){
		(void)boot->close_event(contract->notify_event);
		contract->notify_event=NULL;
		contract->registration=NULL;
		return status;
	}
	loaded->unload=unload;
	return EFI_SUCCESS;
}
