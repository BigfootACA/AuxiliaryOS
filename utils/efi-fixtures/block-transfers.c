/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-fixture.h"

static bool range_errors(block_fixture_device*device){
	block_fixture.phase=L"media ID probes precede invalid buffer, length and LBA checks";
	efi_block_io_protocol*block=device->block;
	efi_disk_io_protocol*disk=device->disk;
	efi_block_io_media*media=block->media;
	uint32_t wrong_id=media->media_id^1U;
	uint8_t*buffer=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	uintn_t size=media->block_size;
	if(!block_status(block->read_blocks(block,wrong_id,UINT64_MAX,size-1,(void*)1),EFI_MEDIA_CHANGED)||
		!block_status(block->write_blocks(block,wrong_id,UINT64_MAX,size-1,(void*)1),EFI_MEDIA_CHANGED)||
		!block_status(disk->read_disk(disk,wrong_id,0,1,buffer),EFI_MEDIA_CHANGED)||
		!block_status(disk->write_disk(disk,wrong_id,0,1,buffer),EFI_MEDIA_CHANGED))return false;
	block_fixture.phase=L"BlockIo size, LBA, user-buffer and IoAlign validation";
	if(!block_status(block->read_blocks(block,media->media_id,device->marker.scratch_lba,size-1,buffer),EFI_BAD_BUFFER_SIZE)||
		!block_status(block->read_blocks(block,media->media_id,media->last_block+1,size,buffer),EFI_INVALID_PARAMETER)||
		!block_status(block->read_blocks(block,media->media_id,UINT64_MAX,size,buffer),EFI_INVALID_PARAMETER)||
		!block_status(block->read_blocks(block,media->media_id,0,size,NULL),EFI_INVALID_PARAMETER)||
		!block_status(block->read_blocks(block,media->media_id,0,size,(void*)1),EFI_INVALID_PARAMETER))return false;
	if(media->io_align>1&&!block_status(block->read_blocks(block,media->media_id,0,size,buffer+1),EFI_INVALID_PARAMETER))return false;
	uint64_t capacity=device->marker.block_count*device->marker.block_size;
	block_fixture.phase=L"DiskIo byte ranges and overflow cannot address outside the device";
	if(!block_status(disk->read_disk(disk,media->media_id,capacity,1,buffer),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk(disk,media->media_id,capacity-1,2,buffer),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk(disk,media->media_id,UINT64_MAX,2,buffer),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk(disk,media->media_id,0,1,NULL),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk(disk,media->media_id,0,1,(void*)1),EFI_INVALID_PARAMETER))return false;
	if(device->marker.slot<BLOCK_READONLY){
		if(!block_status(block->write_blocks(block,media->media_id,0,size-1,buffer),EFI_BAD_BUFFER_SIZE)||
			!block_status(block->write_blocks(block,media->media_id,media->last_block+1,size,buffer),EFI_INVALID_PARAMETER)||
			!block_status(disk->write_disk(disk,media->media_id,capacity,1,buffer),EFI_INVALID_PARAMETER))return false;
	}
	return true;
}

static bool readonly_media(block_fixture_device*device){
	block_fixture.phase=L"readonly and mounted media reject raw writes";
	efi_block_io_media*media=device->block->media;
	uint8_t*buffer=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	void*original=block_fixture.buffers[BLOCK_BUFFER_WORK].ptr;
	if(!block_status(device->block->read_blocks(device->block,media->media_id,device->marker.scratch_lba,media->block_size,buffer),EFI_SUCCESS))
		return false;
	memcpy(original,buffer,media->block_size);
	for(uintn_t i=0;i<media->block_size;i++)buffer[i]^=0xA5;
	if(!block_status(device->block->write_blocks(device->block,media->media_id,device->marker.scratch_lba,media->block_size,buffer),EFI_WRITE_PROTECTED)||
		!block_status(device->disk->write_disk(device->disk,media->media_id,device->marker.scratch_lba*media->block_size+1,1,buffer),EFI_WRITE_PROTECTED))
		return false;
	if(!block_status(device->block->read_blocks(device->block,media->media_id,device->marker.scratch_lba,media->block_size,buffer),EFI_SUCCESS))return false;
	return block_valid(block_bytes_equal(original,buffer,media->block_size),L"protected media changed despite returning WRITE_PROTECTED");
}

static bool block_roundtrip(block_fixture_device*device){
	block_fixture.phase=L"512/4096-byte BlockIo roundtrip and parent-relative partition mapping";
	efi_block_io_protocol*block=device->block;
	efi_block_io_media*media=block->media;
	uint8_t*work=block_fixture.buffers[BLOCK_BUFFER_WORK].ptr;
	uint8_t*check=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	uintn_t bytes=media->block_size*EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS;
	for(uintn_t i=0;i<bytes;i++)work[i]=(uint8_t)(i*37+(unsigned)device->marker.slot*19+17);
	if(!block_status(block->write_blocks(block,media->media_id,device->marker.scratch_lba,bytes,work),EFI_SUCCESS)||
		!block_status(block->flush_blocks(block),EFI_SUCCESS)||
		!block_status(block->read_blocks(block,media->media_id,device->marker.scratch_lba,bytes,check),EFI_SUCCESS)||
		!block_valid(block_bytes_equal(work,check,bytes),L"BlockIo roundtrip data differs"))return false;
	return block_partition_check(device,work,bytes);
}

static bool disk_rmw(block_fixture_device*device){
	block_fixture.phase=L"unaligned DiskIo spans blocks and preserves untouched RMW bytes";
	efi_block_io_media*media=device->block->media;
	uint8_t*work=block_fixture.buffers[BLOCK_BUFFER_WORK].ptr;
	uint8_t*check=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	uint8_t*patch=(uint8_t*)block_fixture.buffers[BLOCK_BUFFER_PATCH].ptr+1;
	uintn_t bytes=media->block_size*EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS,count=media->block_size+7;
	uintn_t within=media->block_size-3;
	uint64_t offset=device->marker.scratch_lba*media->block_size+within;
	for(uintn_t i=0;i<count;i++)patch[i]=(uint8_t)(i*13+0xA7);
	if(!block_status(device->disk->write_disk(device->disk,media->media_id,offset,count,patch),EFI_SUCCESS))return false;
	memcpy(work+within,patch,count);
	if(!block_status(device->block->read_blocks(device->block,media->media_id,device->marker.scratch_lba,bytes,check),EFI_SUCCESS)||
		!block_valid(block_bytes_equal(work,check,bytes),L"DiskIo partial write modified neighboring bytes"))return false;
	if(!block_status(device->disk->read_disk(device->disk,media->media_id,offset,count,check+1),EFI_SUCCESS)||
		!block_valid(block_bytes_equal(check+1,patch,count),L"unaligned DiskIo read differs"))return false;
	if(!block_status(device->disk->read_disk(device->disk,media->media_id,0,0,NULL),EFI_SUCCESS)||
		!block_status(device->block->read_blocks(device->block,media->media_id,0,0,NULL),EFI_SUCCESS)||
		!block_status(device->disk->read_disk(device->disk,media->media_id,UINT64_MAX,0,NULL),EFI_INVALID_PARAMETER)||
		!block_status(device->block->read_blocks(device->block,media->media_id,media->last_block+1,0,NULL),EFI_INVALID_PARAMETER))return false;
	return block_partition_check(device,work,bytes);
}

bool block_transfer_tests(block_fixture_device*device){
	if(!range_errors(device))return false;
	block_fixture.phase=L"BlockIo and BlockIo2 reset invoke the fixture device reset callback";
	if(!block_status(device->block->reset(device->block,false),EFI_SUCCESS)||
		!block_status(device->block->reset(device->block,true),EFI_SUCCESS)||
		!block_status(device->block2->reset(device->block2,false),EFI_SUCCESS)||
		!block_status(device->block2->reset(device->block2,true),EFI_SUCCESS))return false;
	if(device->marker.slot>=BLOCK_READONLY)return readonly_media(device);
	return block_roundtrip(device)&&disk_rmw(device);
}
