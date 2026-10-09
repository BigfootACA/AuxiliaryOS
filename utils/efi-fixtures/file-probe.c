/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-fixture.h"

file_fixture_context file_fixture={
	.phase=L"initialization",
	.failure=L"unexpected service status",
	.actual=EFI_COMPROMISED_DATA,
	.expected=EFI_SUCCESS,
};
const efi_guid file_info_guid=EFI_FILE_INFO_ID;
const efi_guid file_system_info_guid=EFI_FILE_SYSTEM_INFO_ID;
const efi_guid file_label_guid=EFI_FILE_SYSTEM_VOLUME_LABEL_ID;
static const efi_guid sfs_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;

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

bool file_status(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	file_fixture.actual=actual;
	file_fixture.expected=expected;
	file_fixture.failure=L"unexpected service status";
	return false;
}

bool file_valid(bool condition,const char16*message){
	if(condition)return true;
	file_fixture.actual=EFI_COMPROMISED_DATA;
	file_fixture.expected=EFI_SUCCESS;
	file_fixture.failure=message;
	return false;
}

bool file_name_equal(const char16*left,const char16*right){
	for(size_t i=0;left[i]||right[i];i++)if(left[i]!=right[i])return false;
	return true;
}

bool file_query(efi_file_protocol*file,const efi_guid*guid,file_info_buffer*buffer,uintn_t*size){
	*size=0;
	if(!file_status(file->get_info(file,guid,size,NULL),EFI_BUFFER_TOO_SMALL))return false;
	if(!file_valid(*size&&*size<=sizeof(buffer->bytes),L"GetInfo required an invalid or unexpectedly large buffer"))return false;
	memset(buffer,0xA5,sizeof(*buffer));
	uintn_t required=*size;
	if(!file_status(file->get_info(file,guid,size,buffer->bytes),EFI_SUCCESS))return false;
	return file_valid(*size==required,L"GetInfo sizing and actual result length differ");
}

static bool contains(efi_file_protocol*root,char16*path){
	efi_file_protocol*file=NULL;
	efi_status status=root->open(root,&file,path,EFI_FILE_MODE_READ,0);
	if(status==EFI_NOT_FOUND)return false;
	if(status!=EFI_SUCCESS||!file)return false;
	return file->close(file)==EFI_SUCCESS;
}

static bool discover(void){
	file_fixture.phase=L"enumerate SimpleFilesystem mounted-volume handles";
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(!file_status(file_fixture.boot->locate_handle_buffer(search_by_protocol,&sfs_guid,NULL,&count,&handles),EFI_SUCCESS))return false;
	bool result=true;
	for(uintn_t i=0;i<count;i++){
		efi_simple_file_system_protocol*sfs=NULL;
		efi_device_path_protocol*path=NULL;
		efi_file_protocol*root=NULL;
		if(!file_status(file_fixture.boot->handle_proto(handles[i],&sfs_guid,(void**)&sfs),EFI_SUCCESS)||
			!file_status(file_fixture.boot->handle_proto(handles[i],&path_guid,(void**)&path),EFI_SUCCESS)||
			!file_valid(sfs&&sfs->revision==EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_REVISION1&&path,L"SFS revision or DevicePath is missing")){
			result=false;
			break;
		}
		if(!file_status(sfs->open_volume(sfs,&root),EFI_SUCCESS)){
			result=false;
			break;
		}
		if(!file_valid(root&&root->revision==EFI_FILE_PROTOCOL_REVISION2,L"OpenVolume did not provide File Protocol revision 2")){
			result=false;
			break;
		}
		file_volume_slot slot=FILE_VOLUME_COUNT;
		if(contains(root,L"\\efi\\probe.efi"))slot=FILE_VOLUME_ROOT;
		else if(contains(root,EFI_FILE_WRITABLE_MARKER))slot=FILE_VOLUME_WRITABLE;
		else if(contains(root,EFI_FILE_READONLY_MARKER))slot=FILE_VOLUME_READONLY;
		if(slot<FILE_VOLUME_COUNT&&!file_fixture.volumes[slot]){
			file_fixture.volumes[slot]=root;
			file_fixture.volume_handles[slot]=handles[i];
		}else if(!file_status(root->close(root),EFI_SUCCESS)){
			result=false;
			break;
		}
	}
	if(!file_status(file_fixture.boot->free_pool(handles),EFI_SUCCESS))return false;
	if(!result)return false;
	for(file_volume_slot slot=FILE_VOLUME_ROOT;slot<FILE_VOLUME_COUNT;slot++)
		if(!file_valid(file_fixture.volumes[slot]!=NULL,L"root, writable or readonly fixture volume was not found"))return false;
	return true;
}

static bool metadata_tests(void){
	file_fixture.phase=L"FileInfo, SystemInfo and VolumeLabel metadata";
	file_info_buffer buffer;
	uintn_t size;
	for(file_volume_slot slot=FILE_VOLUME_ROOT;slot<FILE_VOLUME_COUNT;slot++){
		efi_file_protocol*root=file_fixture.volumes[slot];
		if(!file_query(root,&file_info_guid,&buffer,&size))return false;
		efi_file_info*info=(void*)buffer.bytes;
		if(!file_valid(info->size==size&&(info->attr&EFI_FILE_DIRECTORY)&&!info->file_name[0],L"volume root FileInfo is malformed"))return false;
		if(!file_query(root,&file_system_info_guid,&buffer,&size))return false;
		efi_file_system_info*system=(void*)buffer.bytes;
		bool flags_match=slot==FILE_VOLUME_ROOT||system->read_only==(slot==FILE_VOLUME_READONLY);
		bool valid_system=system->size==size&&flags_match&&system->block_size&&system->free_space<=system->vol_size;
		if(!file_valid(valid_system,L"filesystem size, free space, readonly flag or block size is invalid"))return false;
		if(!file_query(root,&file_label_guid,&buffer,&size)||!file_valid(size>=sizeof(char16),L"volume label lacks a UTF16 terminator"))return false;
	}
	efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_WRITABLE];
	file_info_buffer original;
	uintn_t original_size;
	if(!file_query(root,&file_label_guid,&original,&original_size))return false;
	char16 label[]=L"EFI fixture label";
	if(!file_status(root->set_info(root,&file_label_guid,sizeof(label),label),EFI_SUCCESS)||
		!file_query(root,&file_label_guid,&buffer,&size)||!file_valid(file_name_equal((char16*)buffer.bytes,label),L"VolumeLabel SetInfo did not persist"))
		return false;
	if(!file_status(root->set_info(root,&file_label_guid,original_size,original.bytes),EFI_SUCCESS))return false;
	if(!file_query(root,&file_system_info_guid,&buffer,&size))return false;
	efi_file_system_info*system=(void*)buffer.bytes;
	char16 system_label[]=L"EFI-SFS";
	memcpy(system->vol_label,system_label,sizeof(system_label));
	system->size=offsetof(efi_file_system_info,vol_label)+sizeof(system_label);
	if(!file_status(root->set_info(root,&file_system_info_guid,system->size,buffer.bytes),EFI_SUCCESS)||
		!file_query(root,&file_label_guid,&buffer,&size)||!file_valid(file_name_equal((char16*)buffer.bytes,system_label),L"SystemInfo SetInfo lost its label")||
		!file_status(root->set_info(root,&file_label_guid,original_size,original.bytes),EFI_SUCCESS))return false;
	efi_file_protocol*readonly=file_fixture.volumes[FILE_VOLUME_READONLY];
	if(!file_status(readonly->set_info(readonly,&file_label_guid,sizeof(label),label),EFI_WRITE_PROTECTED))return false;
	const efi_guid unknown={0xFEDCBA19,0x4321,0x9012,{1,2,3,4,5,6,7,8}};
	size=sizeof(buffer);
	return file_status(root->get_info(root,&unknown,&size,buffer.bytes),EFI_UNSUPPORTED);
}

static bool image_test(void){
	file_fixture.phase=L"LoadImage from SimpleFilesystem DevicePath links its device handle";
	efi_device_path_protocol*volume_path=NULL;
	efi_handle device=file_fixture.volume_handles[FILE_VOLUME_ROOT];
	efi_loaded_image_protocol*self=NULL;
	if(!file_status(file_fixture.boot->handle_proto(file_fixture.image,&loaded_guid,(void**)&self),EFI_SUCCESS))return false;
	bool origin=self&&self->device_handle==device&&self->file_path&&
		self->file_path->type==MEDIA_DEVICE_PATH&&self->file_path->sub_type==MEDIA_FILEPATH_DP;
	if(!file_valid(origin,L"direct EFI exec omitted its filesystem device or relative FilePath"))return false;
	if(!file_status(file_fixture.boot->handle_proto(device,&path_guid,(void**)&volume_path),EFI_SUCCESS))return false;
	uint8_t path[2048];
	size_t prefix=0;
	for(;;){
		efi_device_path_protocol*node=(void*)((uint8_t*)volume_path+prefix);
		if(!file_valid(node->length>=sizeof(*node)&&prefix+node->length<=1024,L"invalid mounted-volume DevicePath"))return false;
		if(node->type==DEVICE_PATH_TYPE_END&&node->sub_type==DEVICE_PATH_SUB_TYPE_END)break;
		prefix+=node->length;
	}
	static const char16 name[]=L"\\efi\\HelloWorld.efi";
	memcpy(path,volume_path,prefix);
	efi_device_path_protocol header={MEDIA_DEVICE_PATH,MEDIA_FILEPATH_DP,sizeof(header)+sizeof(name)};
	memcpy(path+prefix,&header,sizeof(header));
	memcpy(path+prefix+sizeof(header),name,sizeof(name));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(path+prefix+header.length,&end,sizeof(end));
	efi_handle image=NULL;
	if(!file_status(file_fixture.boot->load_image(false,file_fixture.image,(void*)path,NULL,0,&image),EFI_SUCCESS))return false;
	efi_loaded_image_protocol*loaded=NULL;
	bool result=file_status(file_fixture.boot->handle_proto(image,&loaded_guid,(void**)&loaded),EFI_SUCCESS);
	if(result){
		bool linked=loaded&&loaded->device_handle==device&&loaded->parent_handle==file_fixture.image&&loaded->system_table==file_fixture.system;
		result=file_valid(linked,L"SFS LoadImage did not link the filesystem device and parent image");
	}
	if(!result){
		(void)file_fixture.boot->unload_image(image);
		return false;
	}
	return file_status(file_fixture.boot->start_image(image,NULL,NULL),EFI_SUCCESS);
}

static bool ownership_tests(void){
	file_fixture.phase=L"stale and cross-domain EFI file handles cannot be used";
	efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_WRITABLE],*file=NULL;
	if(!file_status(root->open(root,&file,EFI_FILE_WRITABLE_MARKER,EFI_FILE_MODE_READ,0),EFI_SUCCESS))return false;
	if(!file_status(file->close(file),EFI_SUCCESS)||!file_status(root->close(file),EFI_INVALID_PARAMETER))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!file_status(file_fixture.boot->handle_proto(file_fixture.image,&loaded_guid,(void**)&loaded),EFI_SUCCESS))return false;
	if(loaded->load_options_size==sizeof(file_fixture_contract)&&loaded->load_options){
		file_fixture_contract*contract=loaded->load_options;
		if(!file_valid(contract->signature==EFI_FILE_FIXTURE_SIGNATURE&&contract->foreign_file,L"invalid file fixture ownership contract"))return false;
		uint8_t byte;
		uintn_t size=1;
		if(!file_status(root->read((void*)contract->foreign_file,&size,&byte),EFI_INVALID_PARAMETER))return false;
	}
	return true;
}

static void cleanup(void){
	file_operation_cleanup();
	if(file_fixture.token_event)(void)file_fixture.boot->close_event(file_fixture.token_event);
	for(file_volume_slot slot=FILE_VOLUME_ROOT;slot<FILE_VOLUME_COUNT;slot++)if(file_fixture.volumes[slot])
		(void)file_fixture.volumes[slot]->close(file_fixture.volumes[slot]);
}

static bool close_volumes(void){
	file_fixture.phase=L"Close releases every mounted-volume file handle";
	for(file_volume_slot slot=FILE_VOLUME_ROOT;slot<FILE_VOLUME_COUNT;slot++){
		efi_file_protocol*root=file_fixture.volumes[slot];
		if(!file_status(root->close(root),EFI_SUCCESS))return false;
		file_fixture.volumes[slot]=NULL;
	}
	return true;
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)file_fixture.system->con_stdout->output_string(file_fixture.system->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	file_fixture.image=image;
	file_fixture.system=system;
	file_fixture.boot=system->boot_services;
	if(!discover()||!metadata_tests()||!file_operation_tests()||!file_async_tests()||!image_test()||!ownership_tests()||
		!file_operation_finish()||!close_volumes())goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI filesystem service probe passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI filesystem probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)file_fixture.phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)file_fixture.failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(file_fixture.actual);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(file_fixture.expected);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	cleanup();
	return EFI_COMPROMISED_DATA;
}
