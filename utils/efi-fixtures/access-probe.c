/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * One thing an EFI program can try, named by the only letter of its load
 * options; it succeeds if that did. user/efi/tests/access.c says who may.
 */

#include<efi/efi_spec.h>
#include<efi/guids/debug_image_info.h>
#include<efi/guids/memory_attributes.h>
#include<efi/protocols/adapter_information.h>
#include<efi/protocols/arp.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/decompress.h>
#include<efi/protocols/device_path_from_text.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/dhcp4.h>
#include<efi/protocols/disk_io.h>
#include<efi/protocols/dns4.h>
#include<efi/protocols/guided_section_extraction.h>
#include<efi/protocols/hash.h>
#include<efi/protocols/hash2.h>
#include<efi/protocols/ip4.h>
#include<efi/protocols/ip4_config2.h>
#include<efi/protocols/ip6_config.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/managed_network.h>
#include<efi/protocols/memory_attribute.h>
#include<efi/protocols/metronome_arch.h>
#include<efi/protocols/partition_info.h>
#include<efi/protocols/security_arch.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/protocols/simple_network.h>
#include<efi/protocols/simple_text_input_ex.h>
#include<efi/protocols/tcp4.h>
#include<efi/protocols/timestamp.h>
#include<efi/protocols/udp4.h>
#include<efi/protocols/unicode_collation.h>
#include<efi/protocols/vlan_config.h>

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

/* All a user's program may find, with nothing that this image did not ask for. */
static const efi_guid protocols[]={
	EFI_LOADED_IMAGE_PROTOCOL_GUID,EFI_LOADED_IMAGE_DEVICE_PATH_PROTOCOL_GUID,EFI_DEVICE_PATH_PROTOCOL_GUID,
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID,EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID,EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID,
	EFI_BLOCK_IO_PROTOCOL_GUID,EFI_BLOCK_IO2_PROTOCOL_GUID,EFI_DISK_IO_PROTOCOL_GUID,EFI_DISK_IO2_PROTOCOL_GUID,
	EFI_PARTITION_INFO_PROTOCOL_GUID,EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
	EFI_HASH_SERVICE_BINDING_PROTOCOL_GUID,EFI_HASH2_SERVICE_BINDING_PROTOCOL_GUID,EFI_DECOMPRESS_PROTOCOL_GUID,
	EFI_CRC32_GUIDED_SECTION_EXTRACTION_GUID,EFI_TIANO_CUSTOM_DECOMPRESS_GUID,
	EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID,EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID,EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID,
	EFI_UNICODE_COLLATION_PROTOCOL_GUID,EFI_UNICODE_COLLATION_PROTOCOL2_GUID,EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID,
	EFI_SECURITY_ARCH_PROTOCOL_GUID,EFI_METRONOME_ARCH_PROTOCOL_GUID,EFI_TIMESTAMP_PROTOCOL_GUID,
	EFI_SIMPLE_NETWORK_PROTOCOL_GUID,EFI_ADAPTER_INFORMATION_PROTOCOL_GUID,EFI_VLAN_CONFIG_PROTOCOL_GUID,
	EFI_MANAGED_NETWORK_SERVICE_BINDING_PROTOCOL_GUID,EFI_ARP_SERVICE_BINDING_PROTOCOL_GUID,
	EFI_IP4_SERVICE_BINDING_PROTOCOL_GUID,EFI_IP4_CONFIG2_PROTOCOL_GUID,EFI_IP6_CONFIG_PROTOCOL_GUID,
	EFI_TCP4_SERVICE_BINDING_PROTOCOL_GUID,EFI_UDP4_SERVICE_BINDING_PROTOCOL_GUID,
	EFI_DHCP4_SERVICE_BINDING_PROTOCOL_GUID,EFI_DNS4_SERVICE_BINDING_PROTOCOL_GUID,
};
static const efi_guid tables[]={
	EFI_RT_PROPERTIES_TABLE_GUID,EFI_MEMORY_ATTRIBUTES_TABLE_GUID,EFI_DEBUG_IMAGE_INFO_TABLE_GUID,
};

static void print_guid(efi_system_table*system,const efi_guid*guid){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[2*sizeof(*guid)+3];
	const uint8_t*bytes=(const uint8_t*)guid;
	size_t at=0;
	for(size_t i=0;i<sizeof(*guid);i++)text[at++]=digits[bytes[i]>>4],text[at++]=digits[bytes[i]&15];
	text[at++]=L'\r',text[at++]=L'\n',text[at]=0;
	system->con_stdout->output_string(system->con_stdout,L"not on the list: ");
	system->con_stdout->output_string(system->con_stdout,text);
}

static bool listed(efi_system_table*system,const efi_guid*guid,const efi_guid*list,size_t count){
	for(size_t i=0;i<count;i++){
		bool same=true;
		for(size_t j=0;j<sizeof(*guid);j++)same&=((const uint8_t*)guid)[j]==((const uint8_t*)&list[i])[j];
		if(same)return true;
	}
	print_guid(system,guid);
	return false;
}

static bool only_listed_protocols(efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	bool good=true;
	if(boot->locate_handle_buffer(search_all_handles,NULL,NULL,&count,&handles)!=EFI_SUCCESS)return false;
	for(uintn_t i=0;i<count;i++){
		efi_guid**guids=NULL;
		uintn_t found=0;
		if(boot->proto_per_handle(handles[i],&guids,&found)!=EFI_SUCCESS)return false;
		for(uintn_t j=0;j<found;j++)good&=listed(system,guids[j],protocols,sizeof(protocols)/sizeof(*protocols));
	}
	return good&&count>0;
}

static bool only_listed_tables(efi_system_table*system){
	bool good=true;
	for(uintn_t i=0;i<system->entries;i++)good&=listed(system,&system->cfg_table[i].guid,tables,sizeof(tables)/sizeof(*tables));
	return good;
}

// sets the clock to what it says already, and turns off no alarm
static efi_status set_clock(efi_runtime_services*runtime){
	efi_time now;
	efi_status status=runtime->get_time(&now,NULL);
	return status==EFI_SUCCESS?runtime->set_time(&now):EFI_ABORTED;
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
		case L'p':return only_listed_protocols(system)?EFI_SUCCESS:EFI_ABORTED;
		case L'c':return only_listed_tables(system)?EFI_SUCCESS:EFI_ABORTED;
		case L'T':return set_clock(system->runtime_services);
		case L't':return set_clock(system->runtime_services)==EFI_UNSUPPORTED&&
			system->runtime_services->set_wakeup_time(false,NULL)==EFI_UNSUPPORTED?EFI_SUCCESS:EFI_ABORTED;
		case L'q':
			system->runtime_services->reset_system(RESET_COLD,EFI_SUCCESS,0,NULL);
			return EFI_SUCCESS;
		case L'x':for(;;)boot->stall(100000);
		default:return EFI_INVALID_PARAMETER;
	}
}
