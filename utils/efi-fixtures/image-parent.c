/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-contract.h"
#include<limits.h>
#include<efi/guids/debug_image_info.h>
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_from_text.h>

#ifndef EFI_IMAGE_PARENT_MODE
#define EFI_IMAGE_PARENT_MODE IMAGE_PARENT_FULL
#endif

extern const uint8_t _binary_image_child_efi_start[],_binary_image_child_efi_end[];
extern const uint8_t _binary_image_bs_driver_efi_start[],_binary_image_bs_driver_efi_end[];
extern const uint8_t _binary_image_rt_driver_efi_start[],_binary_image_rt_driver_efi_end[];

typedef struct image_blob{
	const uint8_t*start;
	const uint8_t*end;
	image_fixture_kind kind;
}image_blob;

typedef struct image_vendor_path{
	vendor_device_path vendor;
	efi_device_path_protocol end;
}image_vendor_path;

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_handle parent_handle,current_child,foreign_handle;
static void*source_copy;
static char16*exit_result;
static image_contract contract;
static image_contract*persistent_contract;
static const char16*phase=L"initialization";
static const char16*failure=L"unexpected service status";
static efi_status actual_status=EFI_COMPROMISED_DATA,expected_status=EFI_SUCCESS;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid marker_guid=EFI_IMAGE_MARKER_PROTOCOL_GUID;
static const efi_guid foreign_guid={0xF163D3B1,0x0382,0x4AD0,{0x9B,0xE8,0x64,0x32,0x07,0x5D,0xA9,0x0A}};
static const image_vendor_path expected_path={
	.vendor={
		.header={DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_VENDOR,sizeof(vendor_device_path)},
		.guid=EFI_IMAGE_MARKER_PROTOCOL_GUID,
	},
	.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
};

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

int memcmp(const void*first,const void*second,size_t size){
	const uint8_t*left=first,*right=second;
	for(size_t index=0;index<size;index++)if(left[index]!=right[index])return left[index]-right[index];
	return 0;
}

static bool status_is(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	actual_status=actual;
	expected_status=expected;
	failure=L"unexpected service status";
	return false;
}

static bool valid(bool condition,const char16*message){
	if(condition)return true;
	actual_status=EFI_COMPROMISED_DATA;
	expected_status=EFI_SUCCESS;
	failure=message;
	return false;
}

static uintn_t blob_size(const image_blob*blob){
	return (uintn_t)(blob->end-blob->start);
}

static bool get_loaded(efi_loaded_image_protocol**loaded){
	return status_is(boot->handle_proto(current_child,&loaded_guid,(void**)loaded),EFI_SUCCESS)&&
		valid(*loaded!=NULL,L"missing LoadedImage interface");
}

static bool debug_image(bool present){
	const efi_guid guid=EFI_DEBUG_IMAGE_INFO_TABLE_GUID;
	efi_debug_image_info_table_header*table=NULL;
	for(uintn_t index=0;index<system_table->entries;index++){
		const efi_configuration_table*entry=system_table->cfg_table+index;
		if(!memcmp(&entry->guid,&guid,sizeof(guid)))table=entry->table;
	}
	if(!valid(table&&!(table->update_status&EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS),L"debug table update incomplete"))return false;
	efi_debug_image_info*entries=(void*)table->efi_debug_image_info_table;
	unsigned matches=0;
	for(uint32_t index=0;index<table->table_size;index++){
		efi_debug_image_info_normal*normal=(void*)entries[index].normal_image;
		if(normal->image_handle!=(uintn_t)current_child)continue;
		matches++;
		efi_loaded_image_protocol*loaded=NULL;
		if(!get_loaded(&loaded)||!valid(normal->image_info_type==EFI_DEBUG_IMAGE_INFO_TYPE_NORMAL&&
			normal->loaded_image_protocol_instance==(uintn_t)loaded&&(void*)loaded!=current_child,
			L"debug image interface differs from HandleProtocol"))return false;
	}
	return valid(matches==(present?1U:0U)&&(table->update_status&EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED),
		L"debug table did not reflect image load or exit");
}

static bool device_path_abi(void){
	const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
	const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
	const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;
	efi_device_path_utilities_protocol*utilities=NULL;
	efi_device_path_to_text_protocol*to_text=NULL;
	efi_device_path_from_text_protocol*from_text=NULL;
	if(!status_is(boot->locate_proto(&utilities_guid,NULL,(void**)&utilities),EFI_SUCCESS)||
		!status_is(boot->locate_proto(&to_text_guid,NULL,(void**)&to_text),EFI_SUCCESS)||
		!status_is(boot->locate_proto(&from_text_guid,NULL,(void**)&from_text),EFI_SUCCESS))return false;
	const char16 expected[]=L"PciRoot(0x0)/Pci(0x1f,0x2)/File(\\EFI\\BOOT\\BOOTAA64.EFI)";
	efi_device_path_protocol*path=from_text->convert_text_to_device_path(expected);
	if(!valid(path!=NULL,L"native DevicePathFromText ABI"))return false;
	char16*text=to_text->convert_device_path_to_text(path,false,false);
	bool same=text&&!memcmp(text,expected,sizeof(expected))&&utilities->get_device_path_size(path)>sizeof(*path)&&
		!utilities->is_device_path_multi_instance(path);
	if(text)boot->free_pool(text);
	boot->free_pool(path);
	efi_device_path_protocol*node=utilities->create_device_node(1,1,6);
	if(!valid(same&&node&&node->type==1&&node->sub_type==1&&node->length==6,L"native DevicePath utility ABI"))return false;
	boot->free_pool(node);
	return true;
}

static bool prepare(const image_blob*blob,image_child_mode mode,efi_status desired){
	contract=(image_contract){
		.signature=EFI_IMAGE_CONTRACT_SIGNATURE,
		.mode=mode,
		.kind=blob->kind,
		.parent=parent_handle,
		.system=system_table,
		.desired_status=desired,
		.unload_status=EFI_SUCCESS,
	};
	if(!status_is(boot->load_image(false,parent_handle,NULL,(void*)blob->start,blob_size(blob),&current_child),EFI_SUCCESS))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!get_loaded(&loaded))return false;
	if(!debug_image(true))return false;
	if(!device_path_abi())return false;
	if(!valid(!loaded->load_options&&!loaded->load_options_size&&!loaded->unload,L"LoadImage initialized patchable fields incorrectly"))
		return false;
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	return true;
}

static bool child_complete(efi_status status,efi_status desired,bool resident){
	if(!status_is(status,desired)||!valid(contract.entries==1&&contract.failure==IMAGE_CHILD_OK,L"child rejected image metadata or options"))
		return false;
	if(!valid(contract.child==current_child,L"entry image handle differs from LoadImage output"))return false;
	if(!resident){
		if(!debug_image(false))return false;
		if(!status_is(boot->unload_image(current_child),EFI_INVALID_PARAMETER))return false;
		void*interface=NULL;
		if(!status_is(boot->handle_proto(current_child,&loaded_guid,&interface),EFI_INVALID_PARAMETER))return false;
		current_child=NULL;
	}
	return true;
}

static bool validation_tests(const image_blob*app){
	phase=L"image argument and source validation";
	efi_handle output=NULL;
	uint8_t malformed[64]={0};
	if(!status_is(boot->install_proto_interface(&foreign_handle,&foreign_guid,efi_native_interface,NULL),EFI_SUCCESS))return false;
	if(!status_is(boot->load_image(false,NULL,NULL,(void*)app->start,blob_size(app),&output),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,foreign_handle,NULL,(void*)app->start,blob_size(app),&output),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,(efi_handle)1,NULL,(void*)app->start,blob_size(app),&output),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,parent_handle,NULL,(void*)app->start,blob_size(app),NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,parent_handle,NULL,(void*)app->start,blob_size(app),(efi_handle*)1),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,parent_handle,NULL,(void*)1,blob_size(app),&output),EFI_INVALID_PARAMETER)||
		!status_is(boot->load_image(false,parent_handle,NULL,malformed,sizeof(malformed),&output),EFI_LOAD_ERROR)||
		!status_is(boot->load_image(false,parent_handle,NULL,NULL,0,&output),EFI_NOT_FOUND))return false;
	if(!status_is(boot->start_image(NULL,NULL,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->start_image(foreign_handle,NULL,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->unload_image((efi_handle)1),EFI_INVALID_PARAMETER)||
		!status_is(boot->unload_image(foreign_handle),EFI_INVALID_PARAMETER)||
		!status_is(boot->exit(foreign_handle,EFI_ABORTED,0,NULL),EFI_INVALID_PARAMETER))return false;
	phase=L"unstarted image UnloadImage and Exit cleanup";
	if(!prepare(app,IMAGE_CHILD_RETURN,EFI_SUCCESS)||!status_is(boot->unload_image(current_child),EFI_SUCCESS)||
		!status_is(boot->start_image(current_child,NULL,NULL),EFI_INVALID_PARAMETER))return false;
	current_child=NULL;
	if(!prepare(app,IMAGE_CHILD_RETURN,EFI_SUCCESS)||!status_is(boot->exit(current_child,EFI_ABORTED,UINTN_MAX,NULL),EFI_SUCCESS)||
		!status_is(boot->unload_image(current_child),EFI_INVALID_PARAMETER))return false;
	current_child=NULL;
	return true;
}

static bool source_snapshot(const image_blob*app){
	phase=L"SourceBuffer snapshot and copied DevicePath";
	uintn_t size=blob_size(app);
	image_vendor_path path=expected_path;
	if(!status_is(boot->alloc_pool(efi_bs_data,size,&source_copy),EFI_SUCCESS))return false;
	memcpy(source_copy,app->start,size);
	if(!status_is(boot->load_image(false,parent_handle,&path.vendor.header,source_copy,size,&current_child),EFI_SUCCESS))return false;
	memset(source_copy,0,size);
	if(!status_is(boot->free_pool(source_copy),EFI_SUCCESS))return false;
	source_copy=NULL;
	memset(&path,0,sizeof(path));
	contract=(image_contract){
		.signature=EFI_IMAGE_CONTRACT_SIGNATURE,
		.mode=IMAGE_CHILD_RETURN,
		.kind=IMAGE_FIXTURE_APPLICATION,
		.parent=parent_handle,
		.system=system_table,
		.path=&expected_path.vendor.header,
		.path_size=sizeof(expected_path),
		.desired_status=EFI_WARN_STALE_DATA,
	};
	efi_loaded_image_protocol*loaded=NULL;
	if(!get_loaded(&loaded))return false;
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	uintn_t size_output=0;
	if(!status_is(boot->start_image(current_child,(uintn_t*)1,&exit_result),EFI_INVALID_PARAMETER)||
		!status_is(boot->start_image(current_child,&size_output,(char16**)1),EFI_INVALID_PARAMETER)||
		!valid(!contract.entries,L"invalid StartImage output entered the image"))return false;
	efi_status status=boot->start_image(current_child,NULL,NULL);
	return child_complete(status,contract.desired_status,false);
}

static bool return_tests(const image_blob*app){
	phase=L"application success, warning and error return statuses";
	static const efi_status statuses[]={EFI_SUCCESS,EFI_WARN_UNKNOWN_GLYPH,EFI_ABORTED};
	for(size_t i=0;i<sizeof(statuses)/sizeof(statuses[0]);i++){
		if(!prepare(app,IMAGE_CHILD_RETURN,statuses[i]))return false;
		if(!child_complete(boot->start_image(current_child,NULL,NULL),statuses[i],false))return false;
	}
	phase=L"nested LoadImage and StartImage restore their parent";
	if(!prepare(app,IMAGE_CHILD_NESTED,EFI_SUCCESS))return false;
	contract.nested_source=app->start;
	contract.nested_size=blob_size(app);
	if(!child_complete(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS,false))return false;
	return valid(contract.nested_entries==1,L"nested image did not execute exactly once");
}

static bool free_exit_source(void){
	if(!contract.exit_source)return true;
	if(!status_is(boot->free_pool(contract.exit_source),EFI_SUCCESS))return false;
	contract.exit_source=NULL;
	return true;
}

static bool exit_tests(const image_blob*app){
	phase=L"Exit validates current image and Unicode payload";
	if(!prepare(app,IMAGE_CHILD_EXIT_VALIDATION,EFI_SUCCESS)||
		!child_complete(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS,false))return false;
	phase=L"ExitData copied Unicode and binary payload with caller FreePool ownership";
	if(!prepare(app,IMAGE_CHILD_EXIT_DATA,EFI_ABORTED))return false;
	uintn_t exit_size=0;
	efi_status status=boot->start_image(current_child,&exit_size,&exit_result);
	if(!child_complete(status,EFI_ABORTED,false))return false;
	static const image_exit_payload expected={
		.text=EFI_IMAGE_EXIT_TEXT,
		.binary={0x91,0x00,0xC4,0xFF,0x27,0x5A},
	};
	if(!valid(exit_size==sizeof(expected)&&exit_result&&exit_result!=contract.exit_source,L"ExitData size or independent copy is incorrect"))
		return false;
	const uint8_t*bytes=(const void*)exit_result,*wanted=(const void*)&expected;
	for(size_t i=0;i<sizeof(expected);i++)if(!valid(bytes[i]==wanted[i],L"ExitData lost Unicode or trailing binary bytes"))return false;
	if(!free_exit_source()||!status_is(boot->free_pool((uint8_t*)exit_result+1),EFI_INVALID_PARAMETER)||
		!status_is(boot->free_pool(exit_result),EFI_SUCCESS)||!status_is(boot->free_pool(exit_result),EFI_INVALID_PARAMETER))return false;
	exit_result=NULL;
	phase=L"StartImage discards unwanted ExitData and Exit ignores size with NULL data";
	if(!prepare(app,IMAGE_CHILD_EXIT_DATA,EFI_ABORTED)||
		!child_complete(boot->start_image(current_child,(uintn_t*)1,NULL),EFI_ABORTED,false)||!free_exit_source())return false;
	phase=L"Exit(EFI_SUCCESS) ignores an invalid ExitData pointer";
	if(!prepare(app,IMAGE_CHILD_EXIT_SUCCESS_DATA,EFI_SUCCESS)||
		!child_complete(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS,false))return false;
	if(!prepare(app,IMAGE_CHILD_EXIT_NULL,EFI_ABORTED))return false;
	exit_size=UINTN_MAX;
	exit_result=(char16*)1;
	if(!child_complete(boot->start_image(current_child,&exit_size,&exit_result),EFI_ABORTED,false))return false;
	return valid(!exit_size&&!exit_result,L"NULL ExitData did not produce an empty result");
}

static bool memory_types(image_fixture_kind kind){
	efi_loaded_image_protocol*loaded=NULL;
	if(!get_loaded(&loaded))return false;
	uintn_t image_start=(uintn_t)loaded->image_base;
	if(!valid(loaded->image_size&&loaded->image_size<=UINTN_MAX-image_start,L"invalid complete image allocation extent"))return false;
	uintn_t image_end=image_start+loaded->image_size;
	uintn_t map_size=0,key=0,desc_size=0;
	uint32_t version=0;
	if(!status_is(boot->get_mem_map(&map_size,NULL,&key,&desc_size,&version),EFI_BUFFER_TOO_SMALL))return false;
	if(!valid(desc_size>=sizeof(efi_memory_descriptor)&&version==1,L"invalid memory-map descriptor size or version"))return false;
	uintn_t capacity=map_size+desc_size*256;
	void*buffer=NULL;
	if(!status_is(boot->alloc_pool(efi_bs_data,capacity,&buffer),EFI_SUCCESS))return false;
	map_size=capacity;
	efi_status status=boot->get_mem_map(&map_size,buffer,&key,&desc_size,&version);
	bool code=false,data=false,complete=false;
	efi_memory_type code_type=efi_bs_code;
	if(kind==IMAGE_FIXTURE_RUNTIME_DRIVER){
		code_type=efi_rs_code;
	}
	if(status==EFI_SUCCESS)for(uintn_t at=0;at<map_size;at+=desc_size){
		efi_memory_descriptor*desc=(void*)((uint8_t*)buffer+at);
		uintn_t start=desc->physical_start.uintn,end=start+desc->pages*4096;
		bool runtime=kind!=IMAGE_FIXTURE_RUNTIME_DRIVER||(desc->attribute&EFI_MEMORY_RUNTIME);
		if((uintn_t)contract.code_address>=start&&(uintn_t)contract.code_address<end)code=desc->type==code_type&&runtime;
		if((uintn_t)contract.data_address>=start&&(uintn_t)contract.data_address<end)data=desc->type==code_type&&runtime;
		if(image_start>=start&&image_end<=end)complete=desc->type==code_type&&runtime&&!(desc->attribute&(EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RP));
	}
	if(!status_is(boot->free_pool(buffer),EFI_SUCCESS)||!status_is(status,EFI_SUCCESS))return false;
	return valid(code&&data&&complete,L"resident image Code allocation does not cover all sections/BSS with correct runtime attributes");
}

static bool event_roundtrip(image_contract*state){
	unsigned before=state->notifications,unloads=state->unloads;
	state->active_unload_status=EFI_NOT_READY;
	if(!status_is(boot->signal_event(state->event),EFI_SUCCESS))return false;
	return valid(
		state->notifications==before+1&&state->active_unload_status==EFI_ACCESS_DENIED&&
		state->unloads==unloads&&state->failure==IMAGE_CHILD_OK,
		L"resident event callback disappeared or active-image UnloadImage was not denied"
	);
}

static bool cancel_event_unload(image_contract*state){
	efi_event event=state->event;
	unsigned before=state->notifications;
	efi_tpl previous=boot->raise_tpl(TPL_CALLBACK);
	efi_status signal=boot->signal_event(event),status=EFI_NOT_READY;
	if(signal==EFI_SUCCESS)status=boot->unload_image(current_child);
	boot->restore_tpl(previous);
	if(!status_is(signal,EFI_SUCCESS)||!status_is(status,EFI_SUCCESS))return false;
	current_child=NULL;
	if(!valid(state->notifications==before,L"unloaded driver executed a pending event callback"))return false;
	return status_is(boot->signal_event(event),EFI_INVALID_PARAMETER);
}

static bool driver_tests(const image_blob*driver){
	phase=driver->kind==IMAGE_FIXTURE_BOOT_DRIVER?L"boot-service driver residency and unload hook":L"runtime driver residency and unload hook";
	if(!prepare(driver,IMAGE_CHILD_RESIDENT,EFI_SUCCESS)||
		!child_complete(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS,true)||!memory_types(driver->kind))return false;
	image_marker_protocol*marker=NULL;
	if(!status_is(boot->handle_proto(current_child,&marker_guid,(void**)&marker),EFI_SUCCESS)||
		!valid(marker&&marker->signature==EFI_IMAGE_CONTRACT_SIGNATURE&&marker->touch,L"resident driver's marker is missing"))return false;
	if(!status_is(marker->touch(&contract,UINT64_C(0x183C29A571D04EF6)),EFI_SUCCESS)||
		!valid(contract.touches==1,L"resident driver's callable code or writable data vanished")||
		!status_is(boot->start_image(current_child,NULL,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->exit(current_child,EFI_ABORTED,0,NULL),EFI_INVALID_PARAMETER))return false;
	if(!valid(marker->contract==&contract&&marker->event==contract.event&&marker->image==current_child,L"driver event metadata is incorrect")||
		!event_roundtrip(&contract))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!get_loaded(&loaded))return false;
	efi_image_unload unload=loaded->unload;
	loaded->unload=NULL;
	if(!status_is(boot->unload_image(current_child),EFI_UNSUPPORTED))return false;
	loaded->unload=unload;
	contract.unload_status=EFI_ACCESS_DENIED;
	if(!status_is(boot->unload_image(current_child),EFI_ACCESS_DENIED)||
		!valid(contract.unloads==1,L"unload denial did not invoke the resident driver")||
		!status_is(marker->touch(&contract,UINT64_C(0xADEF127956382BC0)),EFI_SUCCESS))return false;
	contract.unload_status=EFI_SUCCESS;
	efi_handle unloaded=current_child;
	if(!cancel_event_unload(&contract)||!valid(contract.unloads==2,L"successful unload skipped the hook"))return false;
	void*interface=NULL;
	if(!status_is(boot->locate_proto(&marker_guid,NULL,&interface),EFI_NOT_FOUND)||
		!status_is(boot->unload_image(unloaded),EFI_INVALID_PARAMETER))return false;
	phase=L"warning-status driver entry stays resident until UnloadImage";
	if(!prepare(driver,IMAGE_CHILD_RESIDENT,EFI_WARN_STALE_DATA)||
		!child_complete(boot->start_image(current_child,NULL,NULL),EFI_WARN_STALE_DATA,true)||
		!status_is(boot->unload_image(current_child),EFI_SUCCESS))return false;
	current_child=NULL;
	phase=L"failed driver entry automatically unloads";
	if(!prepare(driver,IMAGE_CHILD_RETURN,EFI_DEVICE_ERROR))return false;
	return child_complete(boot->start_image(current_child,NULL,NULL),EFI_DEVICE_ERROR,false);
}

static bool publish_driver(const image_blob*driver){
	phase=L"producer loads a driver with persistent event data";
	if(!prepare(driver,IMAGE_CHILD_RESIDENT,EFI_SUCCESS))return false;
	if(!status_is(boot->alloc_pool(efi_bs_data,sizeof(*persistent_contract),(void**)&persistent_contract),EFI_SUCCESS))return false;
	*persistent_contract=contract;
	efi_loaded_image_protocol*loaded=NULL;
	if(!get_loaded(&loaded))return false;
	loaded->load_options=persistent_contract;
	if(!status_is(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS))return false;
	if(!valid(
		persistent_contract->entries==1&&persistent_contract->child==current_child&&persistent_contract->failure==IMAGE_CHILD_OK,
		L"producer's resident driver did not accept the persistent contract"
	))return false;
	if(!event_roundtrip(persistent_contract))return false;
	contract=*persistent_contract;
	if(!memory_types(driver->kind))return false;
	current_child=NULL;
	return true;
}

static bool consume_driver(void){
	phase=L"consumer executes driver callbacks after the producer task exited";
	image_marker_protocol*marker=NULL;
	if(!status_is(boot->locate_proto(&marker_guid,NULL,(void**)&marker),EFI_SUCCESS))return false;
	if(!valid(marker&&marker->signature==EFI_IMAGE_CONTRACT_SIGNATURE&&marker->contract&&marker->image&&marker->event&&marker->touch,
		L"producer's retained driver marker is incomplete"))return false;
	persistent_contract=marker->contract;
	current_child=marker->image;
	if(!valid(
		persistent_contract->signature==EFI_IMAGE_CONTRACT_SIGNATURE&&
		persistent_contract->system==system_table&&persistent_contract->child==current_child&&
		persistent_contract->event==marker->event&&persistent_contract->notifications==1,
		L"consumer did not discover a distinct producer's persistent driver"
	))return false;
	if(!status_is(marker->touch(persistent_contract,UINT64_C(0xCF01A826314BADEE)),EFI_SUCCESS)||!event_roundtrip(persistent_contract))return false;
	if(!cancel_event_unload(persistent_contract)||!valid(persistent_contract->unloads==1,L"consumer unload did not execute the driver hook"))
		return false;
	void*interface=NULL;
	if(!status_is(boot->locate_proto(&marker_guid,NULL,&interface),EFI_NOT_FOUND))return false;
	if(!status_is(boot->free_pool(persistent_contract),EFI_SUCCESS))return false;
	persistent_contract=NULL;
	return true;
}

static bool image_handle_count(uintn_t*count){
	efi_handle*handles=NULL;
	if(!status_is(boot->locate_handle_buffer(search_by_protocol,&loaded_guid,NULL,count,&handles),EFI_SUCCESS))return false;
	return status_is(boot->free_pool(handles),EFI_SUCCESS);
}

static bool loader_page_count(uint64_t*pages){
	uintn_t map_size=0,key=0,desc_size=0;
	uint32_t version=0;
	if(!status_is(boot->get_mem_map(&map_size,NULL,&key,&desc_size,&version),EFI_BUFFER_TOO_SMALL))return false;
	if(!valid(desc_size>=sizeof(efi_memory_descriptor)&&version==1,L"invalid memory-map descriptor size or version"))return false;
	uintn_t capacity=map_size+desc_size*256;
	void*buffer=NULL;
	if(!status_is(boot->alloc_pool(efi_bs_data,capacity,&buffer),EFI_SUCCESS))return false;
	map_size=capacity;
	efi_status status=boot->get_mem_map(&map_size,buffer,&key,&desc_size,&version);
	*pages=0;
	if(status==EFI_SUCCESS)for(uintn_t at=0;at<map_size;at+=desc_size){
		efi_memory_descriptor*desc=(void*)((uint8_t*)buffer+at);
		if(desc->type==efi_loader_code||desc->type==efi_loader_data)*pages+=desc->pages;
	}
	if(!status_is(boot->free_pool(buffer),EFI_SUCCESS))return false;
	return status_is(status,EFI_SUCCESS);
}

static bool repeat_tests(const image_blob*app){
	phase=L"repeated image load/start/unload leaves no image handles or image pages";
	uintn_t before=0,after=0;
	uint64_t pages_before=0,pages_after=0;
	if(!image_handle_count(&before)||!loader_page_count(&pages_before))return false;
	for(unsigned i=0;i<32;i++){
		if(!prepare(app,IMAGE_CHILD_RETURN,EFI_SUCCESS))return false;
		if(i&1){
			if(!child_complete(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS,false))return false;
		}else{
			if(!status_is(boot->unload_image(current_child),EFI_SUCCESS))return false;
			current_child=NULL;
		}
	}
	if(!image_handle_count(&after)||!loader_page_count(&pages_after))return false;
	return valid(before==after&&pages_before==pages_after,L"repeated image operations leaked handles or loader pages");
}

static bool file_source_test(void){
	phase=L"native VFS FilePath loads unmodified EDK II HelloWorld";
	static const struct{
		efi_device_path_protocol header;
		char16 name[sizeof(L"/efi/HelloWorld.efi")/sizeof(char16)];
		efi_device_path_protocol end;
	}path={
		.header={MEDIA_DEVICE_PATH,MEDIA_FILEPATH_DP,sizeof(efi_device_path_protocol)+sizeof(L"/efi/HelloWorld.efi")},
		.name=L"/efi/HelloWorld.efi",
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
	};
	if(!status_is(boot->load_image(false,parent_handle,(efi_device_path_protocol*)&path.header,NULL,0,&current_child),EFI_SUCCESS))return false;
	if(!status_is(boot->start_image(current_child,NULL,NULL),EFI_SUCCESS)||
		!status_is(boot->unload_image(current_child),EFI_INVALID_PARAMETER))return false;
	current_child=NULL;
	return true;
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)system_table->con_stdout->output_string(system_table->con_stdout,text);
}

static void cleanup_failed(void){
	if(exit_result&&(uintn_t)exit_result!=1)(void)boot->free_pool(exit_result);
	if(contract.exit_source)(void)boot->free_pool(contract.exit_source);
	if(source_copy)(void)boot->free_pool(source_copy);
	if(current_child){
		contract.unload_status=EFI_SUCCESS;
		if(persistent_contract)persistent_contract->unload_status=EFI_SUCCESS;
		if(boot->unload_image(current_child)==EFI_SUCCESS)current_child=NULL;
	}
	if(persistent_contract&&!current_child)(void)boot->free_pool(persistent_contract);
	if(foreign_handle)(void)boot->uninstall_proto_interface(foreign_handle,&foreign_guid,NULL);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	parent_handle=image;
	system_table=system;
	boot=system->boot_services;
	const image_blob app={_binary_image_child_efi_start,_binary_image_child_efi_end,IMAGE_FIXTURE_APPLICATION};
	const image_blob bs={_binary_image_bs_driver_efi_start,_binary_image_bs_driver_efi_end,IMAGE_FIXTURE_BOOT_DRIVER};
	const image_blob rt={_binary_image_rt_driver_efi_start,_binary_image_rt_driver_efi_end,IMAGE_FIXTURE_RUNTIME_DRIVER};
	switch(EFI_IMAGE_PARENT_MODE){
		case IMAGE_PARENT_PUBLISH:
			if(!publish_driver(&bs))goto failed;
			return system->con_stdout->output_string(system->con_stdout,L"EFI persistent image producer passed\r\n");
		case IMAGE_PARENT_CONSUME:
			if(!consume_driver())goto failed;
			return system->con_stdout->output_string(system->con_stdout,L"EFI persistent image consumer passed\r\n");
		case IMAGE_PARENT_FULL:break;
	}
	if(!validation_tests(&app)||!source_snapshot(&app)||!return_tests(&app)||!exit_tests(&app)||
		!driver_tests(&bs)||!driver_tests(&rt)||!repeat_tests(&app)||!file_source_test())goto failed;
	if(!status_is(boot->uninstall_proto_interface(foreign_handle,&foreign_guid,NULL),EFI_SUCCESS))goto failed;
	foreign_handle=NULL;
	return system->con_stdout->output_string(system->con_stdout,L"EFI image service probe passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI image probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(actual_status);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(expected_status);
	(void)system->con_stdout->output_string(system->con_stdout,L" child failure ");
	output_hex(contract.failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	cleanup_failed();
	return EFI_COMPROMISED_DATA;
}
