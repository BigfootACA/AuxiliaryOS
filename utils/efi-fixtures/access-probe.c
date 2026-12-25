/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * One thing an EFI program can try, named by the only letter of its load
 * options; it succeeds if that did. user/efi/tests/access.c says who may.
 */

#include<efi/efi_spec.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/loaded_image.h>

static const efi_guid block_guid=EFI_BLOCK_IO_PROTOCOL_GUID;
static const efi_guid image_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid probe_guid={0x6b1f0d52,0x90c4,0x4f0e,{0x9a,0x31,0x5e,0x0c,0x77,0x21,0xd4,0x18}};
static const char marker[]="EFI ACCESS DISK";
static uint8_t sector[512] __attribute__((aligned(4096)));

void*memcpy(void*out,const void*in,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=((const uint8_t*)in)[i];
	return out;
}

void*memset(void*out,int value,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=(uint8_t)value;
	return out;
}

// the test's disk, if this Runtime has it and reads from it what the test wrote there
static efi_block_io_protocol*find_disk(efi_boot_services*boot){
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(boot->locate_handle_buffer(search_by_protocol,&block_guid,NULL,&count,&handles)!=EFI_SUCCESS)return NULL;
	for(uintn_t i=0;i<count;i++){
		efi_block_io_protocol*block=NULL;
		if(boot->handle_proto(handles[i],&block_guid,(void**)&block)!=EFI_SUCCESS)continue;
		if(!block->media->media_present||block->media->logical_partition||block->media->block_size!=sizeof(sector))continue;
		if(block->read_blocks(block,block->media->media_id,0,sizeof(sector),sector)!=EFI_SUCCESS)continue;
		bool same=true;
		for(size_t j=0;j<sizeof(marker);j++)same&=sector[j]==(uint8_t)marker[j];
		if(same)return block;
	}
	return NULL;
}

static efi_status write_disk(efi_block_io_protocol*block){
	if(!block)return EFI_NOT_FOUND;
	memset(sector,0xA5,sizeof(sector));
	return block->write_blocks(block,block->media->media_id,1,sizeof(sector),sector);
}

// a disk its node lets the user read only
static bool read_only_disk(efi_block_io_protocol*block){
	return block&&block->media->read_only&&write_disk(block)==EFI_WRITE_PROTECTED&&
		block->flush_blocks(block)==EFI_WRITE_PROTECTED&&block->reset(block,false)==EFI_ACCESS_DENIED;
}

static efi_status variable(efi_runtime_services*runtime,char16*name,bool set){
	uint32_t attributes=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	uint8_t value=1;
	uintn_t size=sizeof(value);
	if(set)return runtime->set_var(name,&probe_guid,attributes,sizeof(value),&value);
	return runtime->get_var(name,&probe_guid,&attributes,&size,&value);
}

// how much memory it gets: succeeds when there is an end to it below 128 MiB
static bool memory_ends(efi_boot_services*boot){
	for(unsigned megabytes=0;megabytes<128;megabytes++){
		efi_address address={0};
		if(boot->alloc_pages(allocate_any_pages,efi_loader_data,256,&address)!=EFI_SUCCESS)return megabytes>0;
	}
	return false;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	efi_loaded_image_protocol*loaded=NULL;
	void*found=NULL;
	efi_handle handle=NULL;
	efi_status status=boot->handle_proto(image,&image_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS)return status;
	if(loaded->load_options_size<sizeof(char16))return EFI_INVALID_PARAMETER;
	switch(*(const char16*)loaded->load_options){
		case L'r':return find_disk(boot)?EFI_SUCCESS:EFI_NOT_FOUND;
		case L'w':return write_disk(find_disk(boot));
		case L'o':return read_only_disk(find_disk(boot))?EFI_SUCCESS:EFI_ABORTED;
		case L's':return variable(system->runtime_services,L"AccessProbeFirst",true);
		case L'g':return variable(system->runtime_services,L"AccessProbeFirst",false);
		case L'S':return variable(system->runtime_services,L"AccessProbeSecond",true);
		case L'G':return variable(system->runtime_services,L"AccessProbeSecond",false);
		case L'i':return boot->install_proto_interface(&handle,&probe_guid,efi_native_interface,(void*)&probe_guid);
		case L'l':return boot->locate_proto(&probe_guid,NULL,&found);
		case L'm':return memory_ends(boot)?EFI_SUCCESS:EFI_ABORTED;
		case L'x':for(;;)boot->stall(100000);
		default:return EFI_INVALID_PARAMETER;
	}
}
