/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-parent.h"

extern const uint8_t _binary_binding_driver_efi_start[],_binary_binding_driver_efi_end[];

static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid root_guid=EFI_BINDING_ROOT_PROTOCOL_GUID;
static const efi_guid owner_guid=EFI_BINDING_OWNER_PROTOCOL_GUID;
static binding_driver_config entry_driver;
static bool saved_enabled[BINDING_DRIVER_COUNT],prepared;

void binding_auto_connect_cleanup(binding_parent_api*api){
	if(entry_driver.created_root){
		(void)api->boot->disconnect_controller(entry_driver.created_root,NULL,NULL);
		efi_status status=api->boot->uninstall_proto_interface(entry_driver.created_root,&root_guid,entry_driver.created_root_interface);
		if(status==EFI_SUCCESS)entry_driver.created_root=NULL;
	}
	if(entry_driver.image&&!entry_driver.created_root){
		if(api->boot->unload_image(entry_driver.image)==EFI_SUCCESS)entry_driver.image=NULL;
	}
	if(prepared){
		for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)api->drivers[id].enabled=saved_enabled[id];
		prepared=false;
	}
}

bool binding_auto_connect_test(binding_parent_api*api){
	*api->phase=L"StartImage automatically connects handles created by a resident driver entry";
	api->reset_trace();
	uintn_t handles_before=0,handles_after=0;
	uint64_t pages_before=0,pages_after=0;
	if(!api->handle_count(&handles_before)||!api->code_page_count(&pages_before))return false;
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++){
		saved_enabled[id]=api->drivers[id].enabled;
		api->drivers[id].enabled=false;
	}
	prepared=true;
	entry_driver=(binding_driver_config){
		.signature=EFI_BINDING_FIXTURE_SIGNATURE,
		.shared=api->shared,
		.id=BINDING_HIGH,
		.role=BINDING_BUS_DRIVER,
		.entry_mode=BINDING_ENTRY_CREATE_ROOT,
		.version=BINDING_VERSION_HIGH,
		.enabled=true,
	};
	uintn_t size=(uintn_t)(_binary_binding_driver_efi_end-_binary_binding_driver_efi_start);
	efi_status status=api->boot->load_image(false,api->image,NULL,(void*)_binary_binding_driver_efi_start,size,&entry_driver.image);
	if(!api->status_is(status,EFI_SUCCESS))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!api->status_is(api->boot->handle_proto(entry_driver.image,&loaded_guid,(void**)&loaded),EFI_SUCCESS)||!loaded)return false;
	loaded->load_options=&entry_driver;
	loaded->load_options_size=sizeof(entry_driver);
	if(!api->status_is(api->boot->start_image(entry_driver.image,NULL,NULL),EFI_SUCCESS))return false;
	if(!api->valid(entry_driver.created_root&&entry_driver.created_root_interface&&entry_driver.supported&&entry_driver.starts==1,
		L"StartImage returned before Supported and Start connected the new controller"))return false;
	binding_endpoint*owner=NULL;
	if(!api->status_is(api->boot->handle_proto(entry_driver.created_root,&owner_guid,(void**)&owner),EFI_SUCCESS))return false;
	if(!api->valid(owner&&owner->owner==BINDING_HIGH&&owner->children[0]&&owner->children[1]&&api->shared->child_pools==EFI_BINDING_CHILDREN,
		L"automatic new-controller connection did not create its bus children"))return false;
	*api->phase=L"automatic connection teardown frees the created controller and driver image";
	if(!api->status_is(api->boot->disconnect_controller(entry_driver.created_root,NULL,NULL),EFI_SUCCESS))return false;
	status=api->boot->uninstall_proto_interface(entry_driver.created_root,&root_guid,entry_driver.created_root_interface);
	if(!api->status_is(status,EFI_SUCCESS))return false;
	entry_driver.created_root=NULL;
	if(!api->status_is(api->boot->unload_image(entry_driver.image),EFI_SUCCESS))return false;
	entry_driver.image=NULL;
	binding_auto_connect_cleanup(api);
	if(!api->handle_count(&handles_after)||!api->code_page_count(&pages_after))return false;
	return api->valid(handles_before==handles_after&&pages_before==pages_after&&!api->shared->child_pools,
		L"automatic StartImage connection leaked controller/binding handles, image code or child pools");
}
