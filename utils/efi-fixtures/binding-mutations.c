/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-parent.h"

static const efi_guid root_guid=EFI_BINDING_ROOT_PROTOCOL_GUID;
static const efi_guid owner_guid=EFI_BINDING_OWNER_PROTOCOL_GUID;
static const efi_guid device_guid=EFI_BINDING_DEVICE_PROTOCOL_GUID;
static const efi_guid side_guid=EFI_BINDING_SIDE_PROTOCOL_GUID;
static binding_endpoint replacement={.signature=EFI_BINDING_FIXTURE_SIGNATURE};
static bool side_installed;

static bool root_interface(binding_parent_api*api,void*expected){
	void*interface=NULL;
	if(!api->status_is(api->boot->handle_proto(*api->root,&root_guid,&interface),EFI_SUCCESS))return false;
	return api->valid(interface==expected,L"protocol mutation replaced the wrong consumed interface");
}

static bool connected_tree(binding_parent_api*api){
	binding_endpoint*owner=NULL;
	if(!api->get_owner(BINDING_HIGH,&owner)||!api->root_open_records(BINDING_HIGH,EFI_BINDING_CHILDREN,true))return false;
	for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++){
		binding_endpoint*device=NULL;
		if(!api->status_is(api->boot->handle_proto(owner->children[i],&device_guid,(void**)&device),EFI_SUCCESS))return false;
		if(!api->valid(device&&device->owner==BINDING_LEAF,L"mutation did not reconnect a previously disconnected leaf driver"))return false;
	}
	return true;
}

void binding_mutation_cleanup(binding_parent_api*api){
	api->shared->reentrant_mutation=false;
	if(!*api->root)return;
	void*interface=NULL;
	efi_status status=api->boot->handle_proto(*api->root,&root_guid,&interface);
	if(status==EFI_UNSUPPORTED)(void)api->boot->install_proto_interface(api->root,&root_guid,efi_native_interface,api->root_endpoint);
	else if(status==EFI_SUCCESS&&interface==&replacement)
		(void)api->boot->reinstall_proto_interface(*api->root,&root_guid,&replacement,api->root_endpoint);
	if(side_installed){
		(void)api->boot->uninstall_proto_interface(*api->root,&side_guid,api->shared->side_interface);
		side_installed=false;
	}
}

bool binding_mutation_tests(binding_parent_api*api){
	*api->phase=L"consumed Reinstall stops, swaps and reconnects the driver tree";
	api->reset_trace();
	api->shared->side_values[0]=UINT64_C(0x142534465768798A);
	api->shared->side_values[1]=UINT64_C(0xB2C3D4E5F6071829);
	api->shared->side_interface=&api->shared->side_values[0];
	api->shared->side_replacement=&api->shared->side_values[1];
	if(!api->status_is(api->boot->install_proto_interface(api->root,&side_guid,efi_native_interface,api->shared->side_interface),EFI_SUCCESS))
		return false;
	side_installed=true;
	if(!api->status_is(api->boot->connect_controller(*api->root,NULL,NULL,true),EFI_SUCCESS)||!connected_tree(api))return false;
	replacement.controller=*api->root;
	api->shared->reentrant_mutation=true;
	efi_status status=api->boot->reinstall_proto_interface(*api->root,&root_guid,api->root_endpoint,&replacement);
	if(!api->status_is(status,EFI_SUCCESS)||!root_interface(api,&replacement)||!connected_tree(api))return false;
	if(!api->valid(api->shared->reentrant_mutations&&api->shared->reentrant_status==EFI_SUCCESS,
		L"Stop callback could not reenter protocol mutation on its controller"))return false;
	void*side=NULL;
	if(!api->status_is(api->boot->handle_proto(*api->root,&side_guid,&side),EFI_SUCCESS)||
		!api->valid(side==api->shared->side_interface,L"nested mutation did not preserve its installed interface"))return false;
	*api->phase=L"denied descendant Stop preserves interface and restores disconnected peers";
	api->drivers[BINDING_LEAF].stop_after=api->drivers[BINDING_LEAF].parent_stops+1;
	api->drivers[BINDING_LEAF].stop_policy=BINDING_STOP_DENY_PARENT;
	unsigned leaf_starts=api->drivers[BINDING_LEAF].starts;
	status=api->boot->reinstall_proto_interface(*api->root,&root_guid,&replacement,api->root_endpoint);
	if(!api->status_is(status,EFI_ACCESS_DENIED)||!root_interface(api,&replacement)||!connected_tree(api))return false;
	if(!api->valid(api->drivers[BINDING_LEAF].starts>leaf_starts,L"failed mutation did not restore the earlier disconnected leaf"))return false;
	api->drivers[BINDING_LEAF].stop_after=0;
	api->drivers[BINDING_LEAF].stop_policy=BINDING_STOP_ALLOW;
	if(!api->status_is(api->boot->reinstall_proto_interface(*api->root,&root_guid,&replacement,api->root_endpoint),EFI_SUCCESS)||
		!root_interface(api,api->root_endpoint)||!connected_tree(api))return false;
	*api->phase=L"multiple uninstall validates every pair before issuing any Stop callback";
	unsigned child_stops=api->drivers[BINDING_HIGH].child_stops,parent_stops=api->drivers[BINDING_HIGH].parent_stops;
	unsigned leaf_stops=api->drivers[BINDING_LEAF].parent_stops;
	status=api->boot->uninstall_multiple_proto_interfaces(
		*api->root,&root_guid,api->root_endpoint,&side_guid,(void*)1,NULL
	);
	if(!api->status_is(status,EFI_INVALID_PARAMETER)||!root_interface(api,api->root_endpoint)||!connected_tree(api))return false;
	if(!api->valid(
		api->drivers[BINDING_HIGH].child_stops==child_stops&&api->drivers[BINDING_HIGH].parent_stops==parent_stops&&
		api->drivers[BINDING_LEAF].parent_stops==leaf_stops,
		L"invalid multiple-uninstall request partially stopped the driver tree"
	))return false;
	*api->phase=L"consumed Uninstall denial preserves original interface and ownership";
	api->drivers[BINDING_HIGH].stop_policy=BINDING_STOP_DENY_CHILDREN;
	status=api->boot->uninstall_proto_interface(*api->root,&root_guid,api->root_endpoint);
	if(!api->status_is(status,EFI_ACCESS_DENIED)||!root_interface(api,api->root_endpoint)||!connected_tree(api))return false;
	api->drivers[BINDING_HIGH].stop_policy=BINDING_STOP_ALLOW;
	*api->phase=L"consumed Uninstall stops the tree and removes the protocol";
	if(!api->status_is(api->boot->uninstall_proto_interface(*api->root,&root_guid,api->root_endpoint),EFI_SUCCESS))return false;
	void*interface=NULL;
	if(!api->status_is(api->boot->handle_proto(*api->root,&root_guid,&interface),EFI_UNSUPPORTED)||
		!api->status_is(api->boot->handle_proto(*api->root,&owner_guid,&interface),EFI_UNSUPPORTED)||
		!api->valid(!api->shared->child_pools,L"consumed Uninstall leaked the child driver tree"))return false;
	api->shared->reentrant_mutation=false;
	*api->phase=L"reinstalling a removed consumed protocol reconnects fresh driver instances";
	if(!api->status_is(api->boot->install_proto_interface(api->root,&root_guid,efi_native_interface,api->root_endpoint),EFI_SUCCESS)||
		!api->status_is(api->boot->connect_controller(*api->root,NULL,NULL,true),EFI_SUCCESS)||!connected_tree(api))return false;
	if(!api->status_is(api->boot->disconnect_controller(*api->root,NULL,NULL),EFI_SUCCESS)||!api->root_disconnected())return false;
	if(!api->status_is(api->boot->uninstall_proto_interface(*api->root,&side_guid,api->shared->side_interface),EFI_SUCCESS))return false;
	side_installed=false;
	return true;
}
