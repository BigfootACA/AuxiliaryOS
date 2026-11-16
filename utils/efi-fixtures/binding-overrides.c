/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-parent.h"
#include<efi/protocols/driver_override.h>

static binding_parent_api*fixture;
static efi_handle platform_handle;
static bool family_installed[2],bus_installed;
static binding_driver_id platform_choice=BINDING_PLATFORM,bus_choice=BINDING_BUS;
static unsigned platform_cursor,bus_cursor;
static bool platform_cycle, bus_cycle, platform_error;
static bool platform_reinstall,platform_churn;
static bool platform_remove;
static unsigned int platform_remove_calls;
static bool family_remove;
static unsigned platform_rounds;
static unsigned int cycle_calls;
static uint32_t family_high=BINDING_VERSION_HIGH,family_low=BINDING_VERSION_LOW;
static const efi_guid platform_guid=EFI_PLATFORM_DRIVER_OVERRIDE_PROTOCOL_GUID;
static const efi_guid family_guid=EFI_DRIVER_FAMILY_OVERRIDE_PROTOCOL_GUID;
static const efi_guid bus_guid=EFI_BUS_SPECIFIC_DRIVER_OVERRIDE_PROTOCOL_GUID;
static const efi_guid binding_guid=EFI_DRIVER_BINDING_PROTOCOL_GUID;
static efi_platform_driver_override_protocol platform;
static efi_driver_family_override_protocol families[2];
static efi_bus_specific_driver_override_protocol bus;

static efi_status next_driver(efi_handle*image,unsigned*cursor,binding_driver_id selected){
	if(!image)return EFI_INVALID_PARAMETER;
	if(!*image)*cursor=0;
	efi_handle candidates[]={*fixture->rival,(efi_handle)1,fixture->drivers[selected].image,fixture->drivers[selected].image};
	if(*cursor>=sizeof(candidates)/sizeof(candidates[0]))return EFI_NOT_FOUND;
	*image=candidates[(*cursor)++];
	return EFI_SUCCESS;
}

static efi_status platform_get_driver(efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_handle*image){
	if(protocol!=&platform||controller!=*fixture->root)return EFI_NOT_FOUND;
	if(platform_remove){
		platform_remove_calls++;
		if(platform_remove_calls==1){
			efi_status status=fixture->boot->uninstall_proto_interface(platform_handle,&platform_guid,&platform);
			if(status!=EFI_SUCCESS)return status;
		}
	}
	if(image&&!*image){
		platform_rounds++;
		if(platform_reinstall||platform_churn){
			efi_handle handle=fixture->drivers[BINDING_LOW].binding;
			void*binding=NULL;
			efi_status status=fixture->boot->handle_proto(handle,&binding_guid,&binding);
			if(status==EFI_SUCCESS)status=fixture->boot->reinstall_proto_interface(handle,&binding_guid,binding,binding);
			if(status!=EFI_SUCCESS)return status;
			platform_reinstall=false;
		}
	}
	if (platform_error)
		return EFI_DEVICE_ERROR;
	if (platform_cycle) {
		if (!image)
			return EFI_INVALID_PARAMETER;
		*image = fixture->drivers[cycle_calls++ % 2 ? BINDING_LOW : BINDING_PLATFORM].image;
		return EFI_SUCCESS;
	}
	return next_driver(image,&platform_cursor,platform_choice);
}

static efi_status platform_get_path(efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_device_path_protocol**path){
	(void)protocol;
	(void)controller;
	(void)path;
	return EFI_UNSUPPORTED;
}

static efi_status platform_loaded(
	efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_device_path_protocol*path,efi_handle image
){
	(void)protocol;
	(void)controller;
	(void)path;
	(void)image;
	return EFI_UNSUPPORTED;
}

static uint32_t family_get_version(efi_driver_family_override_protocol*protocol){
	if(family_remove&&protocol==&families[0]){
		efi_status status=fixture->boot->uninstall_proto_interface(
			fixture->drivers[BINDING_FAMILY_HIGH].binding,&family_guid,&families[0]
		);
		if(status!=EFI_SUCCESS)fixture->shared->failed=true;
		else family_installed[0]=false;
	}
	if(protocol==&families[0])return family_high;
	if(protocol==&families[1])return family_low;
	fixture->shared->failed=true;
	return 0;
}

static efi_status bus_get_driver(efi_bus_specific_driver_override_protocol*protocol,efi_handle*image){
	if(protocol!=&bus)return EFI_INVALID_PARAMETER;
	if (bus_cycle) {
		if (!image)
			return EFI_INVALID_PARAMETER;
		*image = fixture->drivers[cycle_calls++ % 2 ? BINDING_LOW : BINDING_BUS].image;
		return EFI_SUCCESS;
	}
	return next_driver(image,&bus_cursor,bus_choice);
}

static bool connect_winner(binding_driver_id winner,efi_handle*context){
	fixture->reset_trace();
	if(!fixture->status_is(fixture->boot->connect_controller(*fixture->root,context,NULL,false),EFI_SUCCESS))return false;
	binding_endpoint*owner=NULL;
	if(!fixture->get_owner(winner,&owner)||!fixture->root_open_records(winner,EFI_BINDING_CHILDREN,true))return false;
	if(!fixture->status_is(fixture->boot->disconnect_controller(*fixture->root,NULL,NULL),EFI_SUCCESS))return false;
	return fixture->root_disconnected();
}

void binding_override_cleanup(binding_parent_api*api){
	fixture=api;
	if(platform_handle){
		(void)api->boot->uninstall_proto_interface(platform_handle,&platform_guid,&platform);
		platform_handle=NULL;
	}
	for(unsigned i=0;i<2;i++)if(family_installed[i]){
		binding_driver_id id=i?BINDING_FAMILY_LOW:BINDING_FAMILY_HIGH;
		(void)api->boot->uninstall_proto_interface(api->drivers[id].binding,&family_guid,&families[i]);
		family_installed[i]=false;
	}
	if(bus_installed){
		(void)api->boot->uninstall_proto_interface(*api->root,&bus_guid,&bus);
		bus_installed=false;
	}
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)api->drivers[id].enabled=id<=BINDING_LEAF;
}

bool binding_override_tests(binding_parent_api*api){
	fixture=api;
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)api->drivers[id].enabled=true;
	platform=(efi_platform_driver_override_protocol){
		.get_driver=platform_get_driver,
		.get_driver_path=platform_get_path,
		.driver_loaded=platform_loaded,
	};
	families[0]=(efi_driver_family_override_protocol){.get_version=family_get_version};
	families[1]=(efi_driver_family_override_protocol){.get_version=family_get_version};
	bus=(efi_bus_specific_driver_override_protocol){.get_driver=bus_get_driver};
	if(!api->status_is(api->boot->install_proto_interface(&platform_handle,&platform_guid,efi_native_interface,&platform),EFI_SUCCESS))return false;
	for(unsigned i=0;i<2;i++){
		binding_driver_id id=i?BINDING_FAMILY_LOW:BINDING_FAMILY_HIGH;
		if(!api->status_is(api->boot->install_proto_interface(&api->drivers[id].binding,&family_guid,efi_native_interface,&families[i]),EFI_SUCCESS))
			return false;
		family_installed[i]=true;
	}
	if(!api->status_is(api->boot->install_proto_interface(api->root,&bus_guid,efi_native_interface,&bus),EFI_SUCCESS))return false;
	bus_installed=true;
	*api->phase=L"context overrides platform, family, bus and Binding Version";
	efi_handle context[]={api->drivers[BINDING_LOW].image,NULL};
	if(!connect_winner(BINDING_LOW,context))return false;
	*api->phase=L"platform override handles precede family, bus and Binding Version";
	if(!connect_winner(BINDING_PLATFORM,NULL))return false;
	*api->phase=L"dynamic platform override update skips duplicate and unknown image handles";
	platform_choice=BINDING_LOW;
	if(!connect_winner(BINDING_LOW,NULL))return false;
	*api->phase=L"same-count binding replacement restarts override ordering";
	platform_reinstall=true;
	platform_rounds=0;
	if(!connect_winner(BINDING_LOW,NULL)||!api->valid(platform_rounds==2,
		L"binding replacement did not restart override enumeration"))return false;
	*api->phase=L"repeated binding replacement has a finite retry limit";
	platform_churn=true;
	platform_rounds=0;
	efi_status churn_status=api->boot->connect_controller(*api->root,NULL,NULL,false);
	platform_churn=false;
	if(!api->status_is(churn_status,EFI_ABORTED)||!api->valid(platform_rounds==65,
		L"binding replacement did not stop at the retry limit")||!api->root_disconnected())return false;
	*api->phase = L"cyclic platform override stops before exhausting the protocol quota";
	platform_cycle = true;
	cycle_calls = 0;
	if (!api->status_is(api->boot->connect_controller(*api->root, NULL, NULL, false),
		EFI_DEVICE_ERROR))
		return false;
	platform_cycle = false;
	if (!api->valid(cycle_calls <= 4, L"override cycle was not detected promptly"))
		return false;
	if (!api->root_disconnected())
		return false;
	*api->phase=L"removed platform override cannot be called again";
	platform_remove=true;
	platform_remove_calls=0;
	efi_status removed_status=api->boot->connect_controller(*api->root,NULL,NULL,false);
	platform_remove=false;
	platform_handle=NULL;
	if(!api->status_is(removed_status,EFI_ABORTED)||!api->valid(platform_remove_calls==1,
		L"removed platform override was invoked again")||!api->root_disconnected())return false;
	if(!api->status_is(api->boot->install_proto_interface(&platform_handle,&platform_guid,efi_native_interface,&platform),EFI_SUCCESS))return false;
	*api->phase = L"platform override failure is propagated without starting a driver";
	platform_error = true;
	if (!api->status_is(api->boot->connect_controller(*api->root, NULL, NULL, false),
		EFI_DEVICE_ERROR))
		return false;
	platform_error = false;
	if (!api->root_disconnected())
		return false;
	if(!api->status_is(api->boot->uninstall_proto_interface(platform_handle,&platform_guid,&platform),EFI_SUCCESS))return false;
	platform_handle=NULL;
	*api->phase=L"removed family override result cannot affect selection";
	family_remove=true;
	efi_status family_status=api->boot->connect_controller(*api->root,NULL,NULL,false);
	family_remove=false;
	if(!api->status_is(family_status,EFI_ABORTED)||!api->valid(!family_installed[0],
		L"family override did not remove itself")||!api->root_disconnected())return false;
	if(!api->status_is(api->boot->install_proto_interface(&api->drivers[BINDING_FAMILY_HIGH].binding,
		&family_guid,efi_native_interface,&families[0]),EFI_SUCCESS))return false;
	family_installed[0]=true;
	*api->phase=L"family GetVersion descending rank precedes bus and Binding Version";
	if(!connect_winner(BINDING_FAMILY_HIGH,NULL))return false;
	*api->phase=L"dynamic family GetVersion changes selection independently of Binding Version";
	family_high=BINDING_VERSION_LOW;
	family_low=BINDING_VERSION_HIGH;
	if(!connect_winner(BINDING_FAMILY_LOW,NULL))return false;
	for(unsigned i=0;i<2;i++){
		binding_driver_id id=i?BINDING_FAMILY_LOW:BINDING_FAMILY_HIGH;
		if(!api->status_is(api->boot->uninstall_proto_interface(api->drivers[id].binding,&family_guid,&families[i]),EFI_SUCCESS))return false;
		family_installed[i]=false;
	}
	*api->phase=L"bus-specific image override precedes Binding Version";
	if(!connect_winner(BINDING_BUS,NULL))return false;
	*api->phase=L"dynamic bus override skips duplicate and unknown image handles";
	bus_choice=BINDING_LOW;
	if(!connect_winner(BINDING_LOW,NULL))return false;
	*api->phase = L"cyclic bus override stops before exhausting the protocol quota";
	bus_cycle = true;
	cycle_calls = 0;
	if (!api->status_is(api->boot->connect_controller(*api->root, NULL, NULL, false),
		EFI_DEVICE_ERROR))
		return false;
	bus_cycle = false;
	if (!api->valid(cycle_calls <= 4, L"bus override cycle was not detected promptly"))
		return false;
	if (!api->root_disconnected())
		return false;
	if(!api->status_is(api->boot->uninstall_proto_interface(*api->root,&bus_guid,&bus),EFI_SUCCESS))return false;
	bus_installed=false;
	*api->phase=L"Binding Version fallback after all override protocols are removed";
	if(!connect_winner(BINDING_HIGH,NULL))return false;
	binding_override_cleanup(api);
	return true;
}
