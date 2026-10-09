/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-fixture.h"

block_fixture_context block_fixture={
	.phase=L"initialization",
	.failure=L"unexpected service status",
	.actual=EFI_COMPROMISED_DATA,
	.expected=EFI_SUCCESS,
};
static const efi_guid marker_guid=EFI_BLOCK_FIXTURE_PROTOCOL_GUID;
static const efi_guid block_guid=EFI_BLOCK_IO_PROTOCOL_GUID;
static const efi_guid block2_guid=EFI_BLOCK_IO2_PROTOCOL_GUID;
static const efi_guid disk_guid=EFI_DISK_IO_PROTOCOL_GUID;
static const efi_guid disk2_guid=EFI_DISK_IO2_PROTOCOL_GUID;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid partition_guid=EFI_PARTITION_INFO_PROTOCOL_GUID;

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

bool block_status(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	block_fixture.actual=actual;
	block_fixture.expected=expected;
	block_fixture.failure=L"unexpected service status";
	return false;
}

bool block_valid(bool condition,const char16*message){
	if(condition)return true;
	block_fixture.actual=EFI_COMPROMISED_DATA;
	block_fixture.expected=EFI_SUCCESS;
	block_fixture.failure=message;
	return false;
}

bool block_bytes_equal(const void*left,const void*right,size_t bytes){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<bytes;i++)if(a[i]!=b[i])return false;
	return true;
}

static bool device_path(block_fixture_device*device){
	efi_device_path_protocol*path=NULL;
	if(!block_status(block_fixture.boot->handle_proto(device->handle,&path_guid,(void**)&path),EFI_SUCCESS))return false;
	if(!block_valid(path!=NULL,L"block device lacks a DevicePath"))return false;
	size_t offset=0;
	bool partition=false;
	for(unsigned nodes=0;nodes<32;nodes++){
		efi_device_path_protocol*node=(void*)((uint8_t*)path+offset);
		if(!block_valid(node->length>=sizeof(*node)&&offset+node->length<=1024,L"malformed block DevicePath"))return false;
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_HARDDRIVE_DP){
			harddrive_device_path*part=(void*)node;
			bool matches=node->length==sizeof(*part)&&part->part_number==device->marker.partition_number&&
				part->part_start==device->marker.partition_start_lba&&part->part_size==device->marker.block_count;
			if(!block_valid(matches,L"partition DevicePath geometry differs from its parent-relative region"))return false;
			partition=true;
		}
		if(node->type==DEVICE_PATH_TYPE_END&&node->sub_type==DEVICE_PATH_SUB_TYPE_END)
			return block_valid(partition==(device->marker.parent!=NULL),L"parent/partition DevicePath node identity differs");
		offset+=node->length;
	}
	return block_valid(false,L"block DevicePath lacks a bounded end node");
}

static bool partition_info(block_fixture_device*device){
	efi_partition_info_protocol*info=NULL;
	efi_status status=block_fixture.boot->handle_proto(device->handle,&partition_guid,(void**)&info);
	if(!device->marker.parent)return block_status(status,EFI_UNSUPPORTED);
	bool valid_header=info&&info->revision==EFI_PARTITION_INFO_PROTOCOL_REVISION&&info->system<=1;
	if(!block_status(status,EFI_SUCCESS)||!block_valid(valid_header,L"PartitionInfo revision or system flag is invalid"))return false;
	for(size_t i=0;i<sizeof(info->reserved);i++)if(!block_valid(!info->reserved[i],L"PartitionInfo reserved fields are not zero"))return false;
	if(device->marker.slot==BLOCK_PARTITION_512){
		bool matches=info->type==EFI_PARTITION_MBR&&info->info.mbr.start_lba==device->marker.partition_start_lba&&
			info->info.mbr.size_lba==device->marker.block_count;
		return block_valid(matches,L"MBR PartitionInfo geometry differs from its BlockIo region");
	}
	bool matches=info->type==EFI_PARTITION_GPT&&info->info.gpt.start_lba==device->marker.partition_start_lba&&
		info->info.gpt.end_lba>=info->info.gpt.start_lba&&info->info.gpt.end_lba-info->info.gpt.start_lba+1==device->marker.block_count;
	return block_valid(matches,L"GPT PartitionInfo geometry differs from its BlockIo region");
}

static bool media_info(block_fixture_device*device){
	bool interfaces=device->block&&device->block2&&device->disk&&device->disk2&&device->block->reset&&device->block->read_blocks&&
		device->block->write_blocks&&device->block->flush_blocks&&device->block2->reset&&device->block2->read_blocks_ex&&
		device->block2->write_blocks_ex&&device->block2->flush_blocks_ex&&device->disk->read_disk&&device->disk->write_disk&&
		device->disk2->cancel&&device->disk2->read_disk_ex&&device->disk2->write_disk_ex&&device->disk2->flush_disk_ex;
	if(!block_valid(interfaces,L"required media protocol instance or method is missing"))return false;
	bool revisions=device->block->revision>=EFI_BLOCK_IO_PROTOCOL_REVISION1&&device->disk->revision>=EFI_DISK_IO_PROTOCOL_REVISION1&&
		device->disk2->revision>=EFI_DISK_IO2_PROTOCOL_REVISION;
	if(!block_valid(revisions,L"media protocol revision is incompatible"))return false;
	efi_block_io_media*media=device->block->media,*media2=device->block2->media;
	if(!block_valid(media&&media2,L"BlockIo media descriptor is missing"))return false;
	bool partition=device->marker.parent!=NULL;
	bool geometry=media->media_present&&media2->media_present&&media->block_size==device->marker.block_size&&
		media2->block_size==media->block_size&&media->last_block+1==device->marker.block_count&&media2->last_block==media->last_block&&
		media->logical_partition==partition&&media2->logical_partition==partition&&media2->media_id==media->media_id&&
		media2->io_align==media->io_align&&media2->read_only==media->read_only;
	if(!block_valid(geometry,L"BlockIo/BlockIo2 geometry, media IDs or partition flags differ"))return false;
	if(partition&&device->block->revision>=EFI_BLOCK_IO_PROTOCOL_REVISION2){
		bool zero_physical=!media->lowest_aligned_lba&&!media->logical_blocks_per_physical_block;
		if(device->block->revision>=EFI_BLOCK_IO_PROTOCOL_REVISION3)zero_physical&=!media->optimal_transfer_length_granularity;
		if(!block_valid(zero_physical,L"partition media advertises physical alignment/transfer fields forbidden by UEFI"))return false;
	}
	if(!block_valid(media->io_align<=4096&&(!media->io_align||!(media->io_align&(media->io_align-1))),L"unsupported or non-power-of-two IoAlign"))
		return false;
	if(device->marker.slot==BLOCK_READONLY&&!block_valid(media->read_only&&media2->read_only,L"readonly media did not advertise write protection"))
		return false;
	return device_path(device)&&partition_info(device);
}

static bool discover(void){
	block_fixture.phase=L"discover isolated marked block devices and partition handles";
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(!block_status(block_fixture.boot->locate_handle_buffer(search_by_protocol,&marker_guid,NULL,&count,&handles),EFI_SUCCESS))return false;
	bool result=true;
	for(uintn_t i=0;i<count;i++){
		block_fixture_marker*marker=NULL;
		if(!block_status(block_fixture.boot->handle_proto(handles[i],&marker_guid,(void**)&marker),EFI_SUCCESS)){
			result=false;
			break;
		}
		bool valid_marker=marker&&marker->signature==EFI_BLOCK_FIXTURE_SIGNATURE&&marker->slot>=BLOCK_PARENT_512&&marker->slot<BLOCK_FIXTURE_COUNT&&
			(marker->block_size==512||marker->block_size==4096)&&marker->block_count>=EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS&&
			marker->block_count<=UINT64_MAX/marker->block_size&&marker->scratch_blocks>=EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS&&
			marker->scratch_lba<=marker->block_count-EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS;
		if(!block_valid(valid_marker,L"invalid fixture media marker")){
			result=false;
			break;
		}
		block_fixture_device*device=&block_fixture.devices[marker->slot];
		if(!block_valid(!device->handle,L"duplicate fixture slot")){
			result=false;
			break;
		}
		device->handle=handles[i];
		device->marker=*marker;
		block_fixture.current_slot=marker->slot;
		if(!block_status(block_fixture.boot->handle_proto(handles[i],&block_guid,(void**)&device->block),EFI_SUCCESS)||
			!block_status(block_fixture.boot->handle_proto(handles[i],&block2_guid,(void**)&device->block2),EFI_SUCCESS)||
			!block_status(block_fixture.boot->handle_proto(handles[i],&disk_guid,(void**)&device->disk),EFI_SUCCESS)||
			!block_status(block_fixture.boot->handle_proto(handles[i],&disk2_guid,(void**)&device->disk2),EFI_SUCCESS)||!media_info(device)){
			result=false;
			break;
		}
	}
	if(!block_status(block_fixture.boot->free_pool(handles),EFI_SUCCESS)||!result)return false;
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_FIXTURE_COUNT;slot++)
		if(!block_valid(block_fixture.devices[slot].handle!=NULL,L"required fixture media slot was not published"))return false;
	return true;
}

bool block_partition_check(block_fixture_device*device,const void*expected,size_t bytes){
	if(!device->marker.parent)return true;
	block_fixture_slot parent_slot=device->marker.slot==BLOCK_PARTITION_512?BLOCK_PARENT_512:BLOCK_PARENT_4096;
	block_fixture_device*parent=&block_fixture.devices[parent_slot];
	if(!block_valid(parent->handle==device->marker.parent,L"partition marker references an unexpected parent handle"))return false;
	bool contained=parent->marker.block_size==device->marker.block_size&&device->marker.partition_start_lba<=parent->marker.block_count&&
		device->marker.block_count<=parent->marker.block_count-device->marker.partition_start_lba;
	if(!block_valid(contained,L"partition geometry exceeds the parent disk"))return false;
	uint8_t*check=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	efi_lba lba=device->marker.partition_start_lba+device->marker.scratch_lba;
	if(!block_status(parent->block->read_blocks(parent->block,parent->block->media->media_id,lba,bytes,check),EFI_SUCCESS))return false;
	return block_valid(block_bytes_equal(check,expected,bytes),L"partition writes did not translate into the corresponding parent-disk region");
}

static bool prepare_buffers(void){
	block_fixture.phase=L"allocate aligned IO buffers and snapshot writable scratch sectors";
	for(block_buffer_slot slot=BLOCK_BUFFER_WORK;slot<BLOCK_BUFFER_COUNT;slot++){
		efi_address*address=&block_fixture.buffers[slot];
		if(!block_status(block_fixture.boot->alloc_pages(allocate_any_pages,efi_loader_data,EFI_BLOCK_BUFFER_PAGES,address),EFI_SUCCESS))return false;
	}
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_READONLY;slot++){
		block_fixture_device*device=&block_fixture.devices[slot];
		if(!block_status(block_fixture.boot->alloc_pages(allocate_any_pages,efi_loader_data,EFI_BLOCK_BUFFER_PAGES,&device->backup),EFI_SUCCESS))return false;
		uintn_t bytes=device->marker.block_size*EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS;
		efi_status status=device->block->read_blocks(device->block,device->block->media->media_id,device->marker.scratch_lba,bytes,device->backup.ptr);
		if(!block_status(status,EFI_SUCCESS))return false;
		device->saved=true;
	}
	return true;
}

static bool restore_media(void){
	block_fixture.phase=L"restore every writable fixture scratch region";
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_READONLY;slot++){
		block_fixture_device*device=&block_fixture.devices[slot];
		if(!device->saved)continue;
		uintn_t bytes=device->marker.block_size*EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS;
		efi_status status=device->block->write_blocks(device->block,device->block->media->media_id,device->marker.scratch_lba,bytes,device->backup.ptr);
		if(!block_status(status,EFI_SUCCESS)||!block_status(device->block->flush_blocks(device->block),EFI_SUCCESS))return false;
		void*check=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
		status=device->block->read_blocks(device->block,device->block->media->media_id,device->marker.scratch_lba,bytes,check);
		if(!block_status(status,EFI_SUCCESS)||!block_valid(block_bytes_equal(check,device->backup.ptr,bytes),L"restored scratch sectors differ from snapshot"))
			return false;
		device->saved=false;
	}
	return true;
}

static bool release_buffers(void){
	block_fixture.phase=L"release marked-media IO buffers and completion event";
	if(block_fixture.event){
		if(!block_status(block_fixture.boot->close_event(block_fixture.event),EFI_SUCCESS))return false;
		block_fixture.event=NULL;
	}
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_READONLY;slot++){
		if(!block_status(block_fixture.boot->free_pages(block_fixture.devices[slot].backup,EFI_BLOCK_BUFFER_PAGES),EFI_SUCCESS))return false;
		block_fixture.devices[slot].backup.uintn=0;
	}
	for(block_buffer_slot slot=BLOCK_BUFFER_WORK;slot<BLOCK_BUFFER_COUNT;slot++){
		if(!block_status(block_fixture.boot->free_pages(block_fixture.buffers[slot],EFI_BLOCK_BUFFER_PAGES),EFI_SUCCESS))return false;
		block_fixture.buffers[slot].uintn=0;
	}
	return true;
}

static void cleanup(void){
	(void)restore_media();
	if(block_fixture.event)(void)block_fixture.boot->close_event(block_fixture.event);
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_READONLY;slot++)if(block_fixture.devices[slot].backup.uintn)
		(void)block_fixture.boot->free_pages(block_fixture.devices[slot].backup,EFI_BLOCK_BUFFER_PAGES);
	for(block_buffer_slot slot=BLOCK_BUFFER_WORK;slot<BLOCK_BUFFER_COUNT;slot++)if(block_fixture.buffers[slot].uintn)
		(void)block_fixture.boot->free_pages(block_fixture.buffers[slot],EFI_BLOCK_BUFFER_PAGES);
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)block_fixture.system->con_stdout->output_string(block_fixture.system->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	block_fixture.system=system;
	block_fixture.boot=system->boot_services;
	if(!discover()||!prepare_buffers())goto failed;
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_FIXTURE_COUNT;slot++){
		block_fixture_device*device=&block_fixture.devices[slot];
		block_fixture.current_slot=slot;
		if(!block_transfer_tests(device)||!block_token_tests(device))goto failed;
	}
	if(!restore_media()||!release_buffers())goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI block service probe passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI block probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)block_fixture.phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)block_fixture.failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; slot ");
	output_hex(block_fixture.current_slot);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(block_fixture.actual);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(block_fixture.expected);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	cleanup();
	return EFI_COMPROMISED_DATA;
}
