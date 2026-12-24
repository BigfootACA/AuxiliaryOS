/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fv2-contract.h"

extern const uint8_t _binary_fv2_hook_efi_start[],_binary_fv2_hook_efi_end[];

static efi_system_table*table;
static efi_boot_services*boot;
static efi_handle parent;
static const efi_guid file_guid=EFI_FV2_FIXTURE_FILE_GUID;
static const efi_guid unknown_guid={0};
static const efi_guid fv_guid=EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID;
static const efi_guid hook_guid=EFI_FV2_HOOK_PROTOCOL_GUID;
#ifndef EFI_FV2_FAULT
static const efi_guid global_guid={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
#endif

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

static bool equal(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<size;i++)if(a[i]!=b[i])return false;
	return true;
}

static bool check(bool condition,const char16*description){
	if(condition)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI FV2 probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)description);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

static bool reads(efi_firmware_volume2_protocol*volume){
	uintn_t size=0;
	uint8_t type=0;
	uint32_t attributes=0,authentication=UINT32_MAX;
	if(!check(volume->read_file(volume,&file_guid,NULL,&size,&type,&attributes,&authentication)==EFI_SUCCESS&&
		size&&type==EFI_FV_FILE_APPLICATION,L"metadata-only ReadFile"))return false;
	uintn_t expected=size;
	void*buffer=NULL;
	if(!check(volume->read_file(volume,&file_guid,&buffer,&size,&type,&attributes,&authentication)==EFI_SUCCESS&&
		buffer&&size==expected&&!authentication,L"allocated ReadFile"))return false;
	uint8_t short_data[8]={0};
	void*short_buffer=short_data;
	size=sizeof(short_data);
	if(!check(
		volume->read_file(volume,&file_guid,&short_buffer,&size,&type,&attributes,&authentication)==EFI_WARN_BUFFER_TOO_SMALL&&
		size==expected&&short_buffer==short_data&&equal(short_data,buffer,sizeof(short_data)),
		L"truncated ReadFile copies data and required size"
	))return false;
	if(!check(boot->free_pool(buffer)==EFI_SUCCESS,L"ReadFile buffer has AllocatePool ownership"))return false;
	buffer=NULL;
	size=0;
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_PE32,0,&buffer,&size,&authentication)==EFI_SUCCESS&&
		buffer&&size>2&&((uint8_t*)buffer)[0]=='M'&&((uint8_t*)buffer)[1]=='Z',L"nested GenSec PE32 extraction"))return false;
	expected=size;
	short_buffer=short_data;
	size=sizeof(short_data);
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_PE32,0,&short_buffer,&size,&authentication)==EFI_WARN_BUFFER_TOO_SMALL&&
		size==expected&&equal(buffer,short_data,sizeof(short_data)),L"truncated ReadSection"))return false;
	if(!check(boot->free_pool(buffer)==EFI_SUCCESS,L"ReadSection buffer has AllocatePool ownership"))return false;
	buffer=NULL;
	size=0;
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_USER_INTERFACE,0,&buffer,&size,&authentication)==EFI_SUCCESS&&
		size==sizeof(L"Firmware volume fixture")&&equal(buffer,L"Firmware volume fixture",size),L"real upstream UI section"))return false;
	if(!check(boot->free_pool(buffer)==EFI_SUCCESS,L"release UI section"))return false;
	buffer=NULL;
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_PE32,1,&buffer,&size,&authentication)==EFI_NOT_FOUND&&!buffer,
		L"section instances are zero-based and bounded"))return false;
	if(!check(volume->read_file(volume,&unknown_guid,NULL,&size,&type,&attributes,&authentication)==EFI_NOT_FOUND,
		L"unknown file identity"))return false;
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_PE32,0,NULL,&size,&authentication)==EFI_INVALID_PARAMETER,
		L"ReadSection requires the buffer pointer"))return false;
	if(!check(volume->write_file(volume,1,EFI_FV_UNRELIABLE_WRITE,NULL)==EFI_WRITE_PROTECTED&&
		volume->write_file(volume,1,(efi_fv_write_policy)2,NULL)==EFI_INVALID_PARAMETER,L"read-only writes and invalid policy"))return false;
	return check(volume->get_info(volume,&unknown_guid,&size,NULL)==EFI_UNSUPPORTED&&
		volume->set_info(volume,&unknown_guid,0,NULL)==EFI_UNSUPPORTED,L"unknown GetInfo and SetInfo types");
}

static bool enumeration(efi_firmware_volume2_protocol*volume,efi_firmware_volume2_protocol*child){
	uintn_t key[2]={0};
	uint8_t type=EFI_FV_FILE_ALL;
	efi_guid name={0};
	uint32_t attributes=0;
	uintn_t size=0;
	if(!check(volume->key_size==sizeof(key),L"real opaque cursor size"))return false;
	if(!check(volume->next_file(volume,key,&type,&name,&attributes,&size)==EFI_SUCCESS&&
		type==EFI_FV_FILE_APPLICATION&&equal(&name,&file_guid,sizeof(name))&&size,L"enumerate the actual FFS file"))return false;
	uintn_t saved_key[2];
	memcpy(saved_key,key,sizeof(key));
	if(!check(child->next_file(child,key,&type,&name,&attributes,&size)==EFI_INVALID_PARAMETER,L"cursor cannot cross volumes"))return false;
	if(!check(volume->next_file(volume,key,&type,&name,&attributes,&size)==EFI_NOT_FOUND&&equal(key,saved_key,sizeof(key))&&
		equal(&name,&file_guid,sizeof(name))&&type==EFI_FV_FILE_APPLICATION&&size,L"EOF preserves outputs and key"))return false;
	memset(key,0,sizeof(key));
	type=EFI_FV_FILE_DRIVER;
	if(!check(volume->next_file(volume,key,&type,&name,&attributes,&size)==EFI_NOT_FOUND&&!key[0]&&!key[1]&&type==EFI_FV_FILE_DRIVER,
		L"type filter and empty search preserve outputs"))return false;
	return true;
}

static void*file_path(efi_fv2_fixture_control*control){
	const efi_device_path_protocol*node=control->path;
	uintn_t prefix=0;
	while(node->type!=DEVICE_PATH_TYPE_END){
		if(node->length<sizeof(*node)||node->length>4096U||prefix>4096U-node->length)return NULL;
		prefix+=node->length;
		node=(const void*)((const uint8_t*)control->path+prefix);
	}
	uint8_t*path=NULL;
	uintn_t size=prefix+sizeof(media_fw_vol_filepath_device_path)+sizeof(*node);
	if(boot->alloc_pool(efi_bs_data,size,(void**)&path)!=EFI_SUCCESS)return NULL;
	memcpy(path,control->path,prefix);
	media_fw_vol_filepath_device_path file={
		.header={MEDIA_DEVICE_PATH,MEDIA_PIWG_FW_FILE_DP,sizeof(file)},
		.fv_file_name=file_guid,
	};
	memcpy(path+prefix,&file,sizeof(file));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(path+prefix+sizeof(file),&end,sizeof(end));
	return path;
}

#ifndef EFI_FV2_FAULT
static void diagnostic_value(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[20]=L" 0x0000000000000000";
	for(unsigned i=0;i<16;i++)text[18-i]=digits[(value>>(i*4))&15];
	table->con_stdout->output_string(table->con_stdout,text);
}

static bool load_child(efi_fv2_fixture_control*control,void*path,efi_fv2_fixture_mode mode,efi_status expected){
	control->mode=mode;
	unsigned calls=control->calls;
	efi_handle child=NULL;
	efi_status status=boot->load_image(false,parent,path,NULL,0,&child);
	if(!check(status==expected&&control->calls==calls+1,L"LoadImage calls the actual resident ReadSection hook exactly once")){
		table->con_stdout->output_string(table->con_stdout,L"EFI FV2 mode/status/expected/calls:");
		diagnostic_value(mode);
		diagnostic_value(status);
		diagnostic_value(expected);
		diagnostic_value(control->calls-calls);
		table->con_stdout->output_string(table->con_stdout,L"\r\n");
		return false;
	}
	if(control->allocation&&!check(
		boot->free_pool(control->allocation)==EFI_INVALID_PARAMETER,L"LoadImage consumes or releases its returned Pool"
	))return false;
	if(expected!=EFI_SUCCESS)return check(!child,L"rejected FV image does not publish a child handle");
	efi_loaded_image_protocol*loaded=NULL;
	if(!check(boot->handle_proto(child,&loaded_guid,(void**)&loaded)==EFI_SUCCESS&&loaded&&
		loaded->device_handle==control->volume_handle&&loaded->file_path->type==MEDIA_DEVICE_PATH&&
		loaded->file_path->sub_type==MEDIA_PIWG_FW_FILE_DP,L"LoadedImage retains the actual FV handle and FvFile suffix"))return false;
	if(!check(boot->start_image(child,NULL,NULL)==EFI_SUCCESS,L"extracted unmodified PE executes through StartImage"))return false;
	return check(boot->unload_image(child)==EFI_INVALID_PARAMETER,L"returning applications are already unloaded");
}

static bool secure_boot_rejects_unsigned(efi_fv2_fixture_control*control,void*path){
	static const char16 name[]=L"SecureBoot";
	uint8_t enabled=1,disabled=0;
	if(!check(table->runtime_services->set_var(name,&global_guid,EFI_VARIABLE_ATTRIBUTE_BS_RT,
		sizeof(enabled),&enabled)==EFI_SUCCESS,L"enable Secure Boot for the unsigned FV probe"))return false;
	control->mode=FV2_FIXTURE_AUTH_NONE;
	unsigned calls=control->calls;
	efi_handle child=NULL;
	efi_status status=boot->load_image(false,parent,path,NULL,0,&child);
	bool good=check(status==EFI_SECURITY_VIOLATION&&control->calls==calls&&!child,
		L"Secure Boot rejects an unsigned FV before ReadSection and child publication");
	if(child)(void)boot->unload_image(child);
	if(!check(table->runtime_services->set_var(name,&global_guid,EFI_VARIABLE_ATTRIBUTE_BS_RT,
		sizeof(disabled),&disabled)==EFI_SUCCESS,L"restore Secure Boot state after the probe"))good=false;
	return good;
}

static bool image_sources(efi_fv2_fixture_control*control,void*path){
	if(!load_child(control,path,FV2_FIXTURE_FORWARD,EFI_SUCCESS))return false;
	if(!load_child(control,path,FV2_FIXTURE_AUTH_FAILED,EFI_SECURITY_VIOLATION))return false;
	if(!load_child(control,path,FV2_FIXTURE_AUTH_NONE,EFI_SUCCESS))return false;
	if(!load_child(control,path,FV2_FIXTURE_AUTH_SIGNED_NOT_TESTED,EFI_SECURITY_VIOLATION))return false;
	if(!secure_boot_rejects_unsigned(control,path))return false;
	if(!load_child(control,path,FV2_FIXTURE_INVALID_BUFFER,EFI_INVALID_PARAMETER))return false;
	if(!load_child(control,path,FV2_FIXTURE_OBJECT_BUFFER,EFI_INVALID_PARAMETER))return false;
	if(!load_child(control,path,FV2_FIXTURE_ZERO_SIZE,EFI_LOAD_ERROR))return false;
	if(!load_child(control,path,FV2_FIXTURE_OVERSIZE,EFI_OUT_OF_RESOURCES))return false;
	if(!load_child(control,path,FV2_FIXTURE_REMOVE,EFI_MEDIA_CHANGED)||!check(!control->mutation_status,L"hook uninstalls its FV2 protocol"))return false;
	efi_handle handle=control->volume_handle;
	if(!check(
		boot->install_proto_interface(&handle,&fv_guid,efi_native_interface,control->volume)==EFI_SUCCESS,L"restore the same FV2 Handle"
	))return false;
	if(!load_child(control,path,FV2_FIXTURE_REPLACE,EFI_MEDIA_CHANGED)||!check(!control->mutation_status,L"hook reinstalls a new interface"))return false;
	if(!check(
		boot->reinstall_proto_interface(handle,&fv_guid,&control->replacement,control->volume)==EFI_SUCCESS,L"restore interface identity"
	))return false;
	memmap_device_path saved;
	memcpy(&saved,control->path,sizeof(saved));
	if(!load_child(control,path,FV2_FIXTURE_PATH_CHANGE,EFI_MEDIA_CHANGED))return false;
	memcpy(control->path,&saved,sizeof(saved));
	if(!load_child(control,path,FV2_FIXTURE_UNLOAD,EFI_SUCCESS))return false;
	return check(control->mutation_status==EFI_ACCESS_DENIED,L"a resident callback image is pinned during ReadSection");
}

static bool status_attributes(efi_firmware_volume2_protocol*volume){
	uint64_t attributes=0;
	if(!check(volume->get_attributes(volume,&attributes)==EFI_SUCCESS&&(attributes&EFI_FV2_READ_STATUS)&&
		!(attributes&EFI_FV2_WRITE_ENABLE_CAP),L"real initial read-only capabilities"))return false;
	uint64_t original=attributes;
	attributes|=EFI_FV2_WRITE_STATUS;
	if(!check(volume->set_attributes(volume,&attributes)==EFI_INVALID_PARAMETER,L"write enable is unsupported without changing attributes"))return false;
	attributes=original&~EFI_FV2_READ_STATUS;
	if(!check(volume->set_attributes(volume,&attributes)==EFI_SUCCESS&&!(attributes&EFI_FV2_READ_STATUS),L"disable reads"))return false;
	void*buffer=NULL;
	uintn_t size=0;
	uint32_t authentication=0;
	if(!check(volume->read_section(volume,&file_guid,EFI_SECTION_PE32,0,&buffer,&size,&authentication)==EFI_ACCESS_DENIED,
		L"disabled read is actually denied"))return false;
	attributes=original|EFI_FV2_LOCK_STATUS;
	if(!check(volume->set_attributes(volume,&attributes)==EFI_SUCCESS&&(attributes&EFI_FV2_LOCK_STATUS),L"enable reads and lock atomically"))return false;
	uint64_t locked=attributes;
	attributes=0;
	if(!check(
		volume->set_attributes(volume,&attributes)==EFI_ACCESS_DENIED&&!attributes,L"locked status rejects later changes without output writes"
	))return false;
	return check(volume->get_attributes(volume,&attributes)==EFI_SUCCESS&&attributes==locked,L"lock preserves real capabilities and status");
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	table=system;
	boot=system->boot_services;
	parent=image;
	efi_handle driver=NULL;
	uintn_t driver_size=_binary_fv2_hook_efi_end-_binary_fv2_hook_efi_start;
	if(!check(boot->load_image(false,image,NULL,(void*)_binary_fv2_hook_efi_start,driver_size,&driver)==EFI_SUCCESS,
		L"load an independent real PE driver for the FV hook"))return EFI_LOAD_ERROR;
	if(!check(boot->start_image(driver,NULL,NULL)==EFI_SUCCESS,L"start the resident hook driver"))return EFI_LOAD_ERROR;
	efi_fv2_fixture_control*control=NULL;
	if(!check(boot->handle_proto(driver,&hook_guid,(void**)&control)==EFI_SUCCESS&&control&&control->driver==driver,
		L"resident driver publishes its control interface"))return EFI_PROTOCOL_ERROR;
	efi_firmware_volume2_protocol*child_volume=NULL;
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(!check(boot->locate_handle_buffer(search_by_protocol,&fv_guid,NULL,&count,&handles)==EFI_SUCCESS&&count==2,
		L"both real parent and child volumes are visible"))return EFI_NOT_FOUND;
	for(uintn_t i=0;i<count;i++){
		efi_firmware_volume2_protocol*volume=NULL;
		if(boot->handle_proto(handles[i],&fv_guid,(void**)&volume)==EFI_SUCCESS&&volume->parent==control->volume_handle)child_volume=volume;
	}
	(void)boot->free_pool(handles);
	if(!check(child_volume!=NULL,L"child ParentHandle links to the actual FV"))return EFI_COMPROMISED_DATA;
	/* Direct protocol checks use the second volume, leaving the hook counter
	 * dedicated to actual LoadImage calls against the parent. */
	if(!reads(child_volume)||!enumeration(control->volume,child_volume))return EFI_COMPROMISED_DATA;
	void*path=file_path(control);
	if(!check(path!=NULL,L"build a complete real FvFile DevicePath"))return EFI_OUT_OF_RESOURCES;
#ifdef EFI_FV2_FAULT
	control->mode=FV2_FIXTURE_FAULT;
	efi_handle never=NULL;
	(void)boot->load_image(false,image,path,NULL,0,&never);
	return EFI_ABORTED;
#else
	if(!image_sources(control,path))return EFI_COMPROMISED_DATA;
	if(!check(boot->free_pool(path)==EFI_SUCCESS,L"release caller-owned FvFile path"))return EFI_DEVICE_ERROR;
	efi_firmware_volume2_protocol*volume=control->volume;
	if(!check(boot->unload_image(driver)==EFI_SUCCESS,L"resident hook unload succeeds after the operation releases its pin"))return EFI_DEVICE_ERROR;
	if(!status_attributes(volume))return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI FV2 standard protocol and image-source probe passed\r\n");
#endif
}
