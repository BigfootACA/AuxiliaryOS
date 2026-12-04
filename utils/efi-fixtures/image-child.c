/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-contract.h"
#include<limits.h>

#ifndef EFI_IMAGE_CHILD_KIND
#define EFI_IMAGE_CHILD_KIND IMAGE_FIXTURE_APPLICATION
#endif

static efi_boot_services*boot;
static efi_handle image_handle;
static image_contract*shared_contract;
static volatile uint64_t writable_cookie;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid marker_guid=EFI_IMAGE_MARKER_PROTOCOL_GUID;

extern efi_status efi_entry(efi_handle image,efi_system_table*system);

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

static efi_status fail(image_child_failure reason){
	if(shared_contract)shared_contract->failure=reason;
	return EFI_COMPROMISED_DATA;
}

static efi_status marker_touch(image_contract*contract,uint64_t cookie){
	if(contract!=shared_contract||!contract||contract->child!=image_handle)return EFI_INVALID_PARAMETER;
	writable_cookie=cookie;
	contract->touches++;
	return writable_cookie==cookie?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

static image_marker_protocol marker={
	.signature=EFI_IMAGE_CONTRACT_SIGNATURE,
	.touch=marker_touch,
};

static void event_notify(efi_event event,void*context){
	image_contract*contract=context;
	if(contract!=shared_contract||event!=contract->event){
		(void)fail(IMAGE_CHILD_BAD_EVENT);
		return;
	}
	contract->notifications++;
	contract->active_unload_status=boot->unload_image(image_handle);
	if(contract->active_unload_status!=EFI_ACCESS_DENIED)(void)fail(IMAGE_CHILD_BAD_EVENT);
}

static efi_status unload(efi_handle image){
	if(image!=image_handle||!shared_contract)return EFI_INVALID_PARAMETER;
	shared_contract->unloads++;
	if(shared_contract->unload_status!=EFI_SUCCESS)return shared_contract->unload_status;
	return boot->uninstall_proto_interface(image,&marker_guid,&marker);
}

static efi_status nested_run(efi_handle image,efi_system_table*system){
	image_contract nested={
		.signature=EFI_IMAGE_CONTRACT_SIGNATURE,
		.mode=IMAGE_CHILD_RETURN,
		.kind=IMAGE_FIXTURE_APPLICATION,
		.parent=image,
		.system=system,
		.desired_status=EFI_WARN_STALE_DATA,
	};
	efi_handle child=NULL;
	efi_status status=boot->load_image(false,image,NULL,(void*)shared_contract->nested_source,shared_contract->nested_size,&child);
	if(status!=EFI_SUCCESS)return fail(IMAGE_CHILD_BAD_NESTED);
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(child,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS||!loaded){
		(void)boot->unload_image(child);
		return fail(IMAGE_CHILD_BAD_NESTED);
	}
	loaded->load_options=&nested;
	loaded->load_options_size=sizeof(nested);
	status=boot->start_image(child,NULL,NULL);
	shared_contract->nested_entries=nested.entries;
	if(status!=nested.desired_status||nested.failure!=IMAGE_CHILD_OK||nested.entries!=1)
		return fail(IMAGE_CHILD_BAD_NESTED);
	if(boot->unload_image(child)!=EFI_INVALID_PARAMETER)return fail(IMAGE_CHILD_BAD_NESTED);
	return shared_contract->desired_status;
}

static efi_status exit_validation(efi_handle image){
	char16 unterminated[]={L'x'};
	if(boot->exit(shared_contract->parent,EFI_ABORTED,0,NULL)!=EFI_INVALID_PARAMETER)return fail(IMAGE_CHILD_BAD_EXIT);
	if(boot->exit(image,EFI_ABORTED,sizeof(image_exit_payload),(char16*)1)!=EFI_INVALID_PARAMETER)
		return fail(IMAGE_CHILD_BAD_EXIT);
	if(boot->exit(image,EFI_ABORTED,sizeof(unterminated),unterminated)!=EFI_INVALID_PARAMETER)
		return fail(IMAGE_CHILD_BAD_EXIT);
	return shared_contract->desired_status;
}

static efi_status exit_with_data(efi_handle image){
	image_exit_payload*payload=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,sizeof(*payload),(void**)&payload);
	if(status!=EFI_SUCCESS)return status;
	static const image_exit_payload expected={
		.text=EFI_IMAGE_EXIT_TEXT,
		.binary={0x91,0x00,0xC4,0xFF,0x27,0x5A},
	};
	memcpy(payload,&expected,sizeof(*payload));
	shared_contract->exit_source=payload;
	status=boot->exit(image,shared_contract->desired_status,sizeof(*payload),payload->text);
	(void)boot->free_pool(payload);
	shared_contract->exit_source=NULL;
	return status==EFI_SUCCESS?fail(IMAGE_CHILD_BAD_EXIT):status;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	image_handle=image;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	if(!loaded->load_options||loaded->load_options_size!=sizeof(image_contract))return EFI_LOAD_ERROR;
	shared_contract=loaded->load_options;
	if(shared_contract->signature!=EFI_IMAGE_CONTRACT_SIGNATURE||shared_contract->kind!=EFI_IMAGE_CHILD_KIND)
		return fail(IMAGE_CHILD_BAD_CONTRACT);
	shared_contract->entries++;
	shared_contract->child=image;
	shared_contract->code_address=(void*)efi_entry;
	shared_contract->data_address=(void*)&writable_cookie;
	if(loaded->parent_handle!=shared_contract->parent)return fail(IMAGE_CHILD_BAD_PARENT);
	if(loaded->system_table!=system||system!=shared_contract->system)return fail(IMAGE_CHILD_BAD_SYSTEM);
	efi_memory_type code=efi_loader_code,data=efi_loader_data;
	if(EFI_IMAGE_CHILD_KIND==IMAGE_FIXTURE_BOOT_DRIVER){
		code=efi_bs_code;
		data=efi_bs_data;
	}else if(EFI_IMAGE_CHILD_KIND==IMAGE_FIXTURE_RUNTIME_DRIVER){
		code=efi_rs_code;
		data=efi_rs_data;
	}
	if(loaded->image_code_type!=code||loaded->image_data_type!=data)return fail(IMAGE_CHILD_BAD_TYPES);
	uintn_t base=(uintn_t)loaded->image_base,entry=(uintn_t)efi_entry;
	if(!base||!loaded->image_size||entry<base||entry-base>=loaded->image_size)return fail(IMAGE_CHILD_BAD_ENTRY);
	if(shared_contract->path_size){
		if(!loaded->file_path||loaded->file_path==shared_contract->path)return fail(IMAGE_CHILD_BAD_PATH);
		const uint8_t*expected=(const void*)shared_contract->path,*actual=(const void*)loaded->file_path;
		for(uintn_t i=0;i<shared_contract->path_size;i++)if(expected[i]!=actual[i])return fail(IMAGE_CHILD_BAD_PATH);
	}
	switch(shared_contract->mode){
		case IMAGE_CHILD_RETURN:return shared_contract->desired_status;
		case IMAGE_CHILD_EXIT_DATA:return exit_with_data(image);
		case IMAGE_CHILD_EXIT_NULL:
			(void)boot->exit(image,shared_contract->desired_status,UINTN_MAX,NULL);
			return fail(IMAGE_CHILD_BAD_EXIT);
		case IMAGE_CHILD_EXIT_SUCCESS_DATA:
			if(boot->exit(image,EFI_SUCCESS,UINTN_MAX,(char16*)1)!=EFI_SUCCESS)
				return fail(IMAGE_CHILD_BAD_EXIT);
			return fail(IMAGE_CHILD_BAD_EXIT);
		case IMAGE_CHILD_EXIT_VALIDATION:return exit_validation(image);
		case IMAGE_CHILD_NESTED:return nested_run(image,system);
		case IMAGE_CHILD_RESIDENT:
			if(EFI_IMAGE_CHILD_KIND==IMAGE_FIXTURE_APPLICATION)return fail(IMAGE_CHILD_BAD_CONTRACT);
			loaded->unload=unload;
			shared_contract->active_unload_status=EFI_NOT_READY;
			efi_status status=boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,event_notify,shared_contract,&shared_contract->event);
			if(status!=EFI_SUCCESS)return status;
			marker.contract=shared_contract;
			marker.image=image;
			marker.event=shared_contract->event;
			if(boot->install_proto_interface(&image,&marker_guid,efi_native_interface,&marker)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
			return shared_contract->desired_status;
	}
	return fail(IMAGE_CHILD_BAD_CONTRACT);
}
