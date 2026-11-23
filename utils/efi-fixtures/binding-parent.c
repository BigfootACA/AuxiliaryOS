/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-parent.h"
#include<efi/protocols/component_name2.h>
#include<efi/protocols/driver_supported_efi_version.h>

extern const uint8_t _binary_binding_driver_efi_start[],_binary_binding_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_handle parent_handle,root_handle,rival_handle;
static binding_fixture_state shared={.signature=EFI_BINDING_FIXTURE_SIGNATURE};
static binding_driver_config drivers[BINDING_DRIVER_COUNT];
static binding_endpoint root_endpoint={.signature=EFI_BINDING_FIXTURE_SIGNATURE};
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid binding_guid=EFI_DRIVER_BINDING_PROTOCOL_GUID;
static const efi_guid root_guid=EFI_BINDING_ROOT_PROTOCOL_GUID;
static const efi_guid owner_guid=EFI_BINDING_OWNER_PROTOCOL_GUID;
static const efi_guid device_guid=EFI_BINDING_DEVICE_PROTOCOL_GUID;
static const efi_guid component_name2_guid=EFI_COMPONENT_NAME2_PROTOCOL_GUID;
static const efi_guid supported_version_guid=EFI_DRIVER_SUPPORTED_EFI_VERSION_PROTOCOL_GUID;
static const efi_guid rival_guid={0xAA308317,0x03B2,0x4C49,{0xAF,0x31,0x62,0x88,0x1A,0xB9,0xE0,0x32}};
static const char16*phase=L"initialization";
static const char16*failure=L"unexpected service status";
static efi_status actual_status=EFI_COMPROMISED_DATA,expected_status=EFI_SUCCESS;
static bool root_disconnected(void);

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

static bool status_is(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	actual_status=actual;
	expected_status=expected;
	failure=L"unexpected service status";
	return false;
}

static bool valid(bool condition,const char16*message){
	if(condition&&!shared.failed)return true;
	actual_status=EFI_COMPROMISED_DATA;
	expected_status=EFI_SUCCESS;
	failure=shared.failed?L"driver callback metadata, remaining path or trace overflow":message;
	return false;
}

static void reset_trace(void){
	shared.trace_count=0;
	shared.failed=false;
	shared.path_required=false;
	shared.mutate_caller_path=false;
	shared.caller_path=NULL;
}

static bool handle_count(uintn_t*count){
	efi_handle*handles=NULL;
	if(!status_is(boot->locate_handle_buffer(search_all_handles,NULL,NULL,count,&handles),EFI_SUCCESS))return false;
	return status_is(boot->free_pool(handles),EFI_SUCCESS);
}

static uint32_t expected_supported_version(binding_driver_id id){
	switch(id){
		case BINDING_LOW:return 0x00020009;
		case BINDING_LEAF:return 0x0002000B;
		default:return 0x0002000A;
	}
}

static bool supported_version_test(binding_driver_config*driver){
	efi_driver_supported_efi_version_protocol*protocol=NULL;
	efi_status status=boot->handle_proto(driver->image,&supported_version_guid,(void**)&protocol);
	phase=L"Driver Supported EFI Version is image-scoped data with a bounded length";
	if(driver->id==BINDING_FAMILY_HIGH)return status_is(status,EFI_UNSUPPORTED);
	if(!status_is(status,EFI_SUCCESS)||!protocol)return false;
	if(driver->id==BINDING_PLATFORM){
		if(!valid(protocol->length==sizeof(uint32_t),L"truncated version length differs"))return false;
	}else{
		if(!valid(protocol->length>=sizeof(*protocol),L"version data is shorter than its known fields"))return false;
		if(!valid(
			protocol->firmware_version==expected_supported_version(driver->id),
			L"driver conformance version differs or was rejected by policy"
		))return false;
	}
	void*wrong_handle=NULL;
	return status_is(boot->handle_proto(driver->binding,&supported_version_guid,&wrong_handle),EFI_UNSUPPORTED);
}

static bool supported_version_removed(efi_handle image){
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=boot->locate_handle_buffer(
		search_by_protocol,(efi_guid*)&supported_version_guid,NULL,&count,&handles
	);
	if(status==EFI_NOT_FOUND)return true;
	if(status!=EFI_SUCCESS)return status_is(status,EFI_SUCCESS);
	bool present=false;
	for(uintn_t i=0;i<count;i++)if(handles[i]==image)present=true;
	efi_status freed=boot->free_pool(handles);
	return status_is(freed,EFI_SUCCESS)&&valid(!present,L"unloaded driver version remained discoverable");
}

static bool code_page_count(uint64_t*pages){
	uintn_t map_size=0,key=0,desc_size=0;
	uint32_t version=0;
	if(!status_is(boot->get_mem_map(&map_size,NULL,&key,&desc_size,&version),EFI_BUFFER_TOO_SMALL))return false;
	if(!valid(desc_size>=sizeof(efi_memory_descriptor)&&version==1,L"invalid memory-map descriptor stride"))return false;
	uintn_t capacity=map_size+256*desc_size;
	void*buffer=NULL;
	if(!status_is(boot->alloc_pool(efi_bs_data,capacity,&buffer),EFI_SUCCESS))return false;
	map_size=capacity;
	efi_status status=boot->get_mem_map(&map_size,buffer,&key,&desc_size,&version);
	*pages=0;
	if(status==EFI_SUCCESS)for(uintn_t at=0;at<map_size;at+=desc_size){
		efi_memory_descriptor*descriptor=(void*)((uint8_t*)buffer+at);
		if(descriptor->type==efi_bs_code)*pages+=descriptor->pages;
	}
	if(!status_is(boot->free_pool(buffer),EFI_SUCCESS))return false;
	return status_is(status,EFI_SUCCESS);
}

static bool load_drivers(void){
	phase=L"DriverBinding handle is independent from its resident image";
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++){
		binding_driver_config*driver=&drivers[id];
		*driver=(binding_driver_config){
			.signature=EFI_BINDING_FIXTURE_SIGNATURE,
			.shared=&shared,
			.id=id,
			.role=id==BINDING_LEAF?BINDING_DEVICE_DRIVER:BINDING_BUS_DRIVER,
			.version=id==BINDING_HIGH?BINDING_VERSION_HIGH:BINDING_VERSION_LOW,
			.enabled=id<=BINDING_LEAF,
			.publish_supported_version=id!=BINDING_FAMILY_HIGH,
			.supported_version_length=id==BINDING_PLATFORM?sizeof(uint32_t):sizeof(efi_driver_supported_efi_version_protocol),
			.supported_firmware_version=expected_supported_version(id),
		};
		uintn_t size=(uintn_t)(_binary_binding_driver_efi_end-_binary_binding_driver_efi_start);
		efi_status status=boot->load_image(false,parent_handle,NULL,(void*)_binary_binding_driver_efi_start,size,&driver->image);
		if(!status_is(status,EFI_SUCCESS))return false;
		efi_loaded_image_protocol*loaded=NULL;
		if(!status_is(boot->handle_proto(driver->image,&loaded_guid,(void**)&loaded),EFI_SUCCESS)||!loaded)return false;
		efi_driver_supported_efi_version_protocol*supported_version=NULL;
		if(!status_is(
			boot->handle_proto(driver->image,&supported_version_guid,(void**)&supported_version),EFI_UNSUPPORTED
		))return false;
		loaded->load_options=driver;
		loaded->load_options_size=sizeof(*driver);
		if(!status_is(boot->start_image(driver->image,NULL,NULL),EFI_SUCCESS))return false;
		if(!supported_version_test(driver))return false;
		efi_driver_binding_protocol*binding=NULL;
		if(!status_is(boot->handle_proto(driver->binding,&binding_guid,(void**)&binding),EFI_SUCCESS))return false;
		if(!valid(
			binding&&binding->image==driver->image&&binding->driver_binding==driver->binding&&
			driver->binding!=driver->image&&binding->version==driver->version&&binding->supported&&binding->start&&binding->stop,
			L"DriverBinding image, binding handle, callbacks or version differ"
		))return false;
	}
	if(!status_is(boot->install_proto_interface(&root_handle,&root_guid,efi_native_interface,&root_endpoint),EFI_SUCCESS)||
		!status_is(boot->install_proto_interface(&rival_handle,&rival_guid,efi_native_interface,NULL),EFI_SUCCESS))return false;
	shared.root=root_handle;
	root_endpoint.controller=root_handle;
	return true;
}

static bool get_owner(binding_driver_id id,binding_endpoint**owner){
	if(!status_is(boot->handle_proto(root_handle,&owner_guid,(void**)owner),EFI_SUCCESS))return false;
	return valid(*owner&&(*owner)->signature==EFI_BINDING_FIXTURE_SIGNATURE&&(*owner)->owner==id,L"unexpected controller owner");
}

static bool text_is(char16*actual,const char16*expected){
	if(!actual||!expected)return false;
	for(size_t i=0;;i++){
		if(actual[i]!=expected[i])return false;
		if(!expected[i])return true;
	}
}

static bool component_name_tests(void){
	efi_component_name2_protocol*protocol=NULL;
	char8 language[]="en-US",unsupported[]="eng";
	char16*name=NULL;
	binding_endpoint*owner=NULL;
	efi_handle controller,child;
	phase=L"Component Name2 validates language and managed controller relationships";
	if(!status_is(boot->handle_proto(drivers[BINDING_HIGH].binding,&component_name2_guid,(void**)&protocol),EFI_SUCCESS)||!protocol)
		return false;
	if(!status_is(protocol->get_driver_name(protocol,language,&name),EFI_SUCCESS)||
		!text_is(name,L"EFI Binding Fixture"))return false;
	if(!status_is(protocol->get_driver_name(protocol,unsupported,&name),EFI_UNSUPPORTED)||
		!status_is(protocol->get_driver_name(protocol,NULL,&name),EFI_INVALID_PARAMETER)||
		!status_is(protocol->get_driver_name(protocol,language,NULL),EFI_INVALID_PARAMETER))return false;
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,true),EFI_SUCCESS)||!get_owner(BINDING_HIGH,&owner))return false;
	controller=owner->controller;
	child=owner->children[0];
	if(!status_is(protocol->get_controller_name(protocol,controller,NULL,language,&name),EFI_SUCCESS)||
		!text_is(name,L"Binding Controller"))return false;
	if(!status_is(protocol->get_controller_name(protocol,controller,child,language,&name),EFI_SUCCESS)||
		!text_is(name,L"Binding Child"))return false;
	if(!status_is(protocol->get_controller_name(protocol,controller,(efi_handle)1,language,&name),EFI_INVALID_PARAMETER)||
		!status_is(protocol->get_controller_name(protocol,controller,rival_handle,language,&name),EFI_UNSUPPORTED)||
		!status_is(protocol->get_controller_name(protocol,controller,NULL,unsupported,&name),EFI_UNSUPPORTED)||
		!status_is(protocol->get_controller_name(protocol,controller,NULL,language,NULL),EFI_INVALID_PARAMETER))return false;
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS)||!root_disconnected())return false;
	if(!status_is(protocol->get_controller_name(protocol,controller,NULL,language,&name),EFI_UNSUPPORTED))return false;
	phase=L"failed driver unload preserves Component Name2";
	void*binding_interface=NULL;
	if(!status_is(boot->open_proto(drivers[BINDING_HIGH].binding,&binding_guid,&binding_interface,
		parent_handle,NULL,EFI_OPEN_PROTOCOL_EXCLUSIVE),EFI_SUCCESS))return false;
	if(!status_is(boot->unload_image(drivers[BINDING_HIGH].image),EFI_ACCESS_DENIED))return false;
	efi_component_name2_protocol*retained=NULL;
	if(!status_is(boot->handle_proto(drivers[BINDING_HIGH].binding,&component_name2_guid,(void**)&retained),EFI_SUCCESS)||
		!valid(retained==protocol,L"failed unload removed Component Name2"))return false;
	return status_is(boot->close_proto(drivers[BINDING_HIGH].binding,&binding_guid,parent_handle,NULL),EFI_SUCCESS);
}

static bool root_open_records(binding_driver_id id,unsigned children,bool managed){
	efi_open_proto_info*info=NULL;
	uintn_t count=0;
	if(!status_is(boot->open_proto_info(root_handle,&root_guid,&info,&count),EFI_SUCCESS))return false;
	unsigned drivers_count=0,children_count=0;
	bool matches=true;
	for(uintn_t i=0;i<count;i++){
		if(info[i].agent!=drivers[id].binding||info[i].count!=1)matches=false;
		if(info[i].attrs==EFI_OPEN_PROTOCOL_BY_DRIVER&&info[i].controller==root_handle)drivers_count++;
		else if(info[i].attrs==EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER)children_count++;
		else matches=false;
	}
	if(!status_is(boot->free_pool(info),EFI_SUCCESS))return false;
	return valid(matches&&drivers_count==(managed?1U:0U)&&children_count==children,L"BY_DRIVER or BY_CHILD_CONTROLLER records differ");
}

static bool root_disconnected(void){
	void*interface=NULL;
	if(!status_is(boot->handle_proto(root_handle,&owner_guid,&interface),EFI_UNSUPPORTED))return false;
	return root_open_records(BINDING_HIGH,0,false)&&valid(!shared.child_pools,L"controller teardown leaked child interface pools");
}

static unsigned trace_index(binding_driver_id id,binding_operation operation,efi_handle controller){
	for(unsigned i=0;i<shared.trace_count&&i<EFI_BINDING_TRACE_LIMIT;i++){
		binding_trace*entry=&shared.trace[i];
		if(entry->driver==id&&entry->operation==operation&&entry->controller==controller)return i;
	}
	return EFI_BINDING_TRACE_LIMIT;
}

static bool leaf_state(binding_endpoint*owner,bool active){
	for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++){
		binding_endpoint*device=NULL;
		efi_status status=boot->handle_proto(owner->children[i],&device_guid,(void**)&device);
		if(!status_is(status,active?EFI_SUCCESS:EFI_UNSUPPORTED))return false;
		if(active&&!valid(device&&device->owner==BINDING_LEAF,L"recursive connection did not start the leaf driver"))return false;
	}
	return true;
}

static bool priority_tests(void){
	phase=L"default descending Version with nonrecursive connection";
	reset_trace();
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,false),EFI_SUCCESS))return false;
	binding_endpoint*owner=NULL;
	if(!get_owner(BINDING_HIGH,&owner)||!leaf_state(owner,false)||!root_open_records(BINDING_HIGH,EFI_BINDING_CHILDREN,true))return false;
	if(!status_is(boot->unload_image(drivers[BINDING_HIGH].image),EFI_ACCESS_DENIED))return false;
	unsigned high=trace_index(BINDING_HIGH,BINDING_SUPPORTED,root_handle),low=trace_index(BINDING_LOW,BINDING_SUPPORTED,root_handle);
	if(!valid(high<low&&high<EFI_BINDING_TRACE_LIMIT,L"drivers were not probed by descending Version"))return false;
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS)||!root_disconnected())return false;
	phase=L"context image order overrides Version and expands a separate binding handle";
	reset_trace();
	efi_handle context[]={drivers[BINDING_LOW].image,NULL};
	if(!status_is(boot->connect_controller(root_handle,context,NULL,false),EFI_SUCCESS)||!get_owner(BINDING_LOW,&owner))return false;
	if(!valid(trace_index(BINDING_LOW,BINDING_START,root_handle)<EFI_BINDING_TRACE_LIMIT,L"image context did not select its DriverBinding"))return false;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_LOW].binding,NULL),EFI_SUCCESS))return false;
	return root_disconnected();
}

static bool remaining_path_test(void){
	phase=L"RemainingDevicePath is snapshotted across Supported and Start callbacks";
	reset_trace();
	struct{
		vendor_device_path vendor;
		efi_device_path_protocol end;
	}path={
		.vendor={
			.header={DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_VENDOR,sizeof(vendor_device_path)},
			.guid=EFI_BINDING_ROOT_PROTOCOL_GUID,
		},
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
	};
	memcpy(shared.expected_path,&path,sizeof(shared.expected_path));
	shared.path_required=true;
	shared.mutate_caller_path=true;
	shared.caller_path=&path.vendor.header;
	if(!status_is(boot->connect_controller(root_handle,NULL,&path.vendor.header,false),EFI_SUCCESS))return false;
	if(!valid(!path.vendor.header.type&&!shared.mutate_caller_path,L"Supported did not mutate the original path buffer"))return false;
	shared.path_required=false;
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS))return false;
	return root_disconnected();
}

static bool recursive_stop_test(void){
	phase=L"recursive children connect and nested leaf Stop precedes bus parent Stop";
	reset_trace();
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,true),EFI_SUCCESS))return false;
	binding_endpoint*owner=NULL;
	if(!get_owner(BINDING_HIGH,&owner)||!leaf_state(owner,true))return false;
	efi_handle children[EFI_BINDING_CHILDREN];
	memcpy(children,owner->children,sizeof(children));
	reset_trace();
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS)||!root_disconnected())return false;
	unsigned child_stop=trace_index(BINDING_HIGH,BINDING_STOP_CHILDREN,root_handle);
	unsigned parent_stop=trace_index(BINDING_HIGH,BINDING_STOP_PARENT,root_handle);
	if(!valid(child_stop<parent_stop&&parent_stop<EFI_BINDING_TRACE_LIMIT,L"bus Stop parent ran before child Stop"))return false;
	for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++){
		if(!valid(trace_index(BINDING_LEAF,BINDING_STOP_PARENT,children[i])<parent_stop,L"leaf driver survived parent Stop"))return false;
	}
	return true;
}

static bool child_stop_test(void){
	phase=L"specific child Stop retains siblings and parent BY_DRIVER ownership";
	reset_trace();
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,false),EFI_SUCCESS))return false;
	binding_endpoint*owner=NULL;
	if(!get_owner(BINDING_HIGH,&owner))return false;
	efi_handle child=owner->children[0],sibling=owner->children[1];
	unsigned parent_stops=drivers[BINDING_HIGH].parent_stops;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,child),EFI_SUCCESS)||
		!valid(!owner->children[0]&&owner->children[1]==sibling&&drivers[BINDING_HIGH].parent_stops==parent_stops,
			L"specific child disconnect stopped its parent or sibling")||!root_open_records(BINDING_HIGH,1,true))return false;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,NULL),EFI_SUCCESS))return false;
	return root_disconnected();
}

static bool denied_stop_test(void){
	phase=L"child Stop denial returns DEVICE_ERROR and retains all opens";
	reset_trace();
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,false),EFI_SUCCESS))return false;
	binding_endpoint*owner=NULL;
	if(!get_owner(BINDING_HIGH,&owner))return false;
	efi_handle children[EFI_BINDING_CHILDREN];
	memcpy(children,owner->children,sizeof(children));
	drivers[BINDING_HIGH].stop_policy=BINDING_STOP_DENY_CHILDREN;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,children[0]),EFI_DEVICE_ERROR)||
		!valid(owner->children[0]==children[0]&&owner->children[1]==children[1],L"denied Stop modified child state")||
		!root_open_records(BINDING_HIGH,EFI_BINDING_CHILDREN,true))return false;
	phase=L"parent Stop error retains BY_DRIVER after child teardown and permits retry";
	drivers[BINDING_HIGH].stop_policy=BINDING_STOP_ERROR_PARENT;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,NULL),EFI_DEVICE_ERROR)||
		!valid(!owner->children[0]&&!owner->children[1],L"successful child Stop did not release its children")||
		!root_open_records(BINDING_HIGH,0,true))return false;
	drivers[BINDING_HIGH].stop_policy=BINDING_STOP_ALLOW;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,NULL),EFI_SUCCESS)||!root_disconnected())return false;
	phase=L"reconnection after complete Stop produces fresh children";
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,true),EFI_SUCCESS)||!get_owner(BINDING_HIGH,&owner)||!leaf_state(owner,true))
		return false;
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS))return false;
	return root_disconnected();
}

static bool exclusive_test(void){
	phase=L"EXCLUSIVE OpenProtocol disconnects incumbent driver and retries acquisition";
	reset_trace();
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,true),EFI_SUCCESS))return false;
	void*interface=NULL;
	efi_status status=boot->open_proto(root_handle,&root_guid,&interface,rival_handle,NULL,EFI_OPEN_PROTOCOL_EXCLUSIVE);
	if(!status_is(status,EFI_SUCCESS)||!valid(interface==&root_endpoint,L"exclusive retry changed the underlying interface"))return false;
	if(!status_is(boot->handle_proto(root_handle,&owner_guid,&interface),EFI_UNSUPPORTED)||
		!status_is(boot->close_proto(root_handle,&root_guid,rival_handle,NULL),EFI_SUCCESS)||!root_disconnected())return false;
	phase=L"failed exclusive disconnect preserves incumbent ownership";
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,false),EFI_SUCCESS))return false;
	drivers[BINDING_HIGH].stop_policy=BINDING_STOP_DENY_CHILDREN;
	status=boot->open_proto(root_handle,&root_guid,&interface,rival_handle,NULL,EFI_OPEN_PROTOCOL_EXCLUSIVE);
	if(!status_is(status,EFI_ACCESS_DENIED)||!root_open_records(BINDING_HIGH,EFI_BINDING_CHILDREN,true))return false;
	drivers[BINDING_HIGH].stop_policy=BINDING_STOP_ALLOW;
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS))return false;
	return root_disconnected();
}

static bool validation_tests(void){
	phase=L"controller, context and remaining-path argument validation";
	reset_trace();
	efi_device_path_protocol malformed={DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_VENDOR,3};
	efi_handle invalid_context[]={(efi_handle)1,NULL};
	if(!status_is(boot->connect_controller(NULL,NULL,NULL,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->connect_controller((efi_handle)1,NULL,NULL,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->connect_controller(root_handle,(efi_handle*)1,NULL,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->connect_controller(root_handle,invalid_context,NULL,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->connect_controller(root_handle,NULL,(efi_device_path_protocol*)1,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->connect_controller(root_handle,NULL,&malformed,false),EFI_INVALID_PARAMETER)||
		!status_is(boot->disconnect_controller(NULL,NULL,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->disconnect_controller(root_handle,(efi_handle)1,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->disconnect_controller(root_handle,NULL,(efi_handle)1),EFI_INVALID_PARAMETER))return false;
	if(!valid(!shared.trace_count,L"invalid controller service arguments entered a guest driver"))return false;
	if(!status_is(boot->disconnect_controller(root_handle,drivers[BINDING_HIGH].binding,NULL),EFI_SUCCESS))return false;
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)drivers[id].enabled=false;
	if(!status_is(boot->connect_controller(root_handle,NULL,NULL,false),EFI_NOT_FOUND))return false;
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)drivers[id].enabled=id<=BINDING_LEAF;
	return true;
}

static bool cleanup(void){
	phase=L"DriverBinding image, binding and controller cleanup";
	if(!status_is(boot->disconnect_controller(root_handle,NULL,NULL),EFI_SUCCESS))return false;
	if(!status_is(boot->uninstall_proto_interface(root_handle,&root_guid,&root_endpoint),EFI_SUCCESS)||
		!status_is(boot->uninstall_proto_interface(rival_handle,&rival_guid,NULL),EFI_SUCCESS))return false;
	root_handle=rival_handle=NULL;
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++){
		if(!status_is(boot->unload_image(drivers[id].image),EFI_SUCCESS))return false;
		if(!supported_version_removed(drivers[id].image))return false;
		drivers[id].image=NULL;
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
	parent_handle=image;
	system_table=system;
	boot=system->boot_services;
	uintn_t before=0,after=0;
	uint64_t pages_before=0,pages_after=0;
	binding_parent_api api={
		.boot=boot,
		.image=parent_handle,
		.shared=&shared,
		.drivers=drivers,
		.root=&root_handle,
		.rival=&rival_handle,
		.root_endpoint=&root_endpoint,
		.phase=&phase,
		.status_is=status_is,
		.valid=valid,
		.reset_trace=reset_trace,
		.get_owner=get_owner,
		.root_open_records=root_open_records,
		.root_disconnected=root_disconnected,
		.handle_count=handle_count,
		.code_page_count=code_page_count,
	};
	if(!handle_count(&before)||!code_page_count(&pages_before)||!load_drivers()||!component_name_tests()||
		!validation_tests()||!priority_tests()||!remaining_path_test()||
		!recursive_stop_test()||!child_stop_test()||!denied_stop_test()||!exclusive_test()||!binding_override_tests(&api)||
		!binding_mutation_tests(&api)||!binding_auto_connect_test(&api)||!cleanup()||!handle_count(&after)||
		!code_page_count(&pages_after)||!valid(before==after&&pages_before==pages_after&&!shared.child_pools,
			L"DriverBinding tests leaked image code, child pools or image/binding/controller handles"))goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI DriverBinding service probe passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI DriverBinding probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(actual_status);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(expected_status);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)drivers[id].stop_policy=BINDING_STOP_ALLOW;
	binding_override_cleanup(&api);
	binding_mutation_cleanup(&api);
	binding_auto_connect_cleanup(&api);
	if(root_handle)(void)boot->disconnect_controller(root_handle,NULL,NULL);
	for(binding_driver_id id=BINDING_HIGH;id<BINDING_DRIVER_COUNT;id++)if(drivers[id].image)(void)boot->unload_image(drivers[id].image);
	if(root_handle)(void)boot->uninstall_proto_interface(root_handle,&root_guid,&root_endpoint);
	if(rival_handle)(void)boot->uninstall_proto_interface(rival_handle,&rival_guid,NULL);
	return EFI_COMPROMISED_DATA;
}
