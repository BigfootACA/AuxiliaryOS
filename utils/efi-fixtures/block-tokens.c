/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-fixture.h"

typedef enum block_token_mode{
	BLOCK_TOKEN_POINTER_NULL,
	BLOCK_TOKEN_EVENT_NULL,
	BLOCK_TOKEN_EVENT,
	BLOCK_TOKEN_MODE_COUNT,
}block_token_mode;

enum{BLOCK_TOKEN_REUSE_ITERATIONS=64};

static bool completion(efi_event event,efi_status*status){
	if(event){
		uintn_t index=1;
		if(!block_status(block_fixture.boot->wait_for_event(1,&event,&index),EFI_SUCCESS))return false;
		if(!block_valid(!index,L"IO2 WaitForEvent returned an unexpected token event index"))return false;
		if(!block_status(block_fixture.boot->check_event(event),EFI_NOT_READY))return false;
	}
	return block_status(*status,EFI_SUCCESS);
}

static bool block_mode(block_fixture_device*device,block_token_mode mode){
	efi_block_io2_token token={.event=mode==BLOCK_TOKEN_EVENT?block_fixture.event:NULL,.status=EFI_NOT_READY};
	efi_block_io2_token*request=mode==BLOCK_TOKEN_POINTER_NULL?NULL:&token;
	efi_block_io2_protocol*block=device->block2;
	efi_block_io_media*media=block->media;
	uintn_t bytes=media->block_size;
	uint8_t*work=block_fixture.buffers[BLOCK_BUFFER_WORK].ptr;
	uint8_t*check=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	if(device->marker.slot<BLOCK_READONLY){
		if(!block_status(block->write_blocks_ex(block,media->media_id,device->marker.scratch_lba,request,bytes,work),EFI_SUCCESS))return false;
		if(request&&!completion(token.event,&token.status))return false;
	}
	token.status=EFI_NOT_READY;
	if(!block_status(block->read_blocks_ex(block,media->media_id,device->marker.scratch_lba,request,bytes,check),EFI_SUCCESS))return false;
	if(request&&!completion(token.event,&token.status))return false;
	if(device->marker.slot<BLOCK_READONLY&&!block_valid(block_bytes_equal(work,check,bytes),L"BlockIo2 token transfer data differs"))return false;
	if(device->marker.slot<BLOCK_READONLY){
		token.status=EFI_NOT_READY;
		if(!block_status(block->flush_blocks_ex(block,request),EFI_SUCCESS))return false;
		if(request&&!completion(token.event,&token.status))return false;
	}
	if(request){
		efi_status completed=token.status;
		if(!block_status(block->reset(block,false),EFI_SUCCESS)||!block_valid(token.status==completed,L"Reset changed an already completed IO2 token"))
			return false;
		if(token.event&&!block_status(block_fixture.boot->check_event(token.event),EFI_NOT_READY))return false;
	}
	return true;
}

static bool disk_mode(block_fixture_device*device,block_token_mode mode){
	efi_disk_io2_token token={.event=mode==BLOCK_TOKEN_EVENT?block_fixture.event:NULL,.status=EFI_NOT_READY};
	efi_disk_io2_token*request=mode==BLOCK_TOKEN_POINTER_NULL?NULL:&token;
	efi_disk_io2_protocol*disk=device->disk2;
	efi_block_io_media*media=device->block->media;
	uint64_t offset=device->marker.scratch_lba*media->block_size+5;
	uint8_t*work=block_fixture.buffers[BLOCK_BUFFER_WORK].ptr;
	uint8_t*check=(uint8_t*)block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr+1;
	uint8_t*patch=(uint8_t*)block_fixture.buffers[BLOCK_BUFFER_PATCH].ptr+1;
	uintn_t bytes=3;
	patch[0]=0xFE;
	patch[1]=0xDC;
	patch[2]=0xAB;
	if(device->marker.slot<BLOCK_READONLY){
		if(!block_status(disk->write_disk_ex(disk,media->media_id,offset,request,bytes,patch),EFI_SUCCESS))return false;
		if(request&&!completion(token.event,&token.status))return false;
		memcpy(work+5,patch,bytes);
	}
	token.status=EFI_NOT_READY;
	if(!block_status(disk->read_disk_ex(disk,media->media_id,offset,request,bytes,check),EFI_SUCCESS))return false;
	if(request&&!completion(token.event,&token.status))return false;
	if(device->marker.slot<BLOCK_READONLY&&!block_valid(block_bytes_equal(check,patch,bytes),L"DiskIo2 unaligned token transfer data differs"))return false;
	if(device->marker.slot<BLOCK_READONLY){
		token.status=EFI_NOT_READY;
		if(!block_status(disk->flush_disk_ex(disk,request),EFI_SUCCESS))return false;
		if(request&&!completion(token.event,&token.status))return false;
	}
	efi_status completed=token.status;
	if(!block_status(disk->cancel(disk),EFI_SUCCESS))return false;
	if(request&&!block_valid(token.status==completed,L"Cancel changed an already completed DiskIo2 token"))return false;
	if(token.event&&!block_status(block_fixture.boot->check_event(token.event),EFI_NOT_READY))return false;
	return true;
}

static bool initiation_errors(block_fixture_device*device){
	block_fixture.phase=L"IO2 rejected requests do not signal their completion event";
	efi_block_io2_protocol*block=device->block2;
	efi_disk_io2_protocol*disk=device->disk2;
	efi_block_io_media*media=block->media;
	void*buffer=block_fixture.buffers[BLOCK_BUFFER_CHECK].ptr;
	efi_block_io2_token block_token={.event=block_fixture.event,.status=EFI_NOT_READY};
	efi_disk_io2_token disk_token={.event=block_fixture.event,.status=EFI_NOT_READY};
	uint32_t wrong_id=media->media_id^1U;
	efi_status status=block->read_blocks_ex(block,wrong_id,UINT64_MAX,(void*)1,media->block_size-1,(void*)1);
	if(!block_status(status,EFI_MEDIA_CHANGED))return false;
	if(!block_status(disk->read_disk_ex(disk,wrong_id,UINT64_MAX,(void*)1,1,(void*)1),EFI_MEDIA_CHANGED))return false;
	status=block->read_blocks_ex(block,wrong_id,UINT64_MAX,&block_token,media->block_size-1,(void*)1);
	if(!block_status(status,EFI_MEDIA_CHANGED)||!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
	status=block->write_blocks_ex(block,wrong_id,UINT64_MAX,&block_token,media->block_size-1,(void*)1);
	if(!block_status(status,EFI_MEDIA_CHANGED)||!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
	if(!block_status(disk->read_disk_ex(disk,wrong_id,0,&disk_token,1,buffer),EFI_MEDIA_CHANGED)||
		!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
	if(!block_status(block->read_blocks_ex(block,media->media_id,0,(void*)1,media->block_size,buffer),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk_ex(disk,media->media_id,0,(void*)1,1,buffer),EFI_INVALID_PARAMETER))return false;
	if(media->io_align>1){
		status=block->read_blocks_ex(block,media->media_id,0,&block_token,media->block_size,(uint8_t*)buffer+1);
		if(!block_status(status,EFI_INVALID_PARAMETER)||!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
	}
	block_token.event=(efi_event)1;
	disk_token.event=(efi_event)1;
	if(!block_status(block->read_blocks_ex(block,media->media_id,0,&block_token,media->block_size,buffer),EFI_INVALID_PARAMETER)||
		!block_status(disk->read_disk_ex(disk,media->media_id,0,&disk_token,1,buffer),EFI_INVALID_PARAMETER))return false;
	if(device->marker.slot>=BLOCK_READONLY){
		block_token.event=block_fixture.event;
		disk_token.event=block_fixture.event;
		status=block->write_blocks_ex(block,media->media_id,device->marker.scratch_lba,&block_token,media->block_size,buffer);
		if(!block_status(status,EFI_WRITE_PROTECTED)||!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
		status=disk->write_disk_ex(disk,media->media_id,device->marker.scratch_lba*media->block_size,&disk_token,1,buffer);
		if(!block_status(status,EFI_WRITE_PROTECTED)||!block_status(block_fixture.boot->check_event(block_fixture.event),EFI_NOT_READY))return false;
	}
	if(!block_status(disk->cancel(NULL),EFI_INVALID_PARAMETER))return false;
	return true;
}

bool block_token_tests(block_fixture_device*device){
	block_fixture.phase=L"BlockIo2/DiskIo2 NULL tokens, blocking tokens and signaled events";
	if(!block_fixture.event&&!block_status(block_fixture.boot->create_event(0,0,NULL,NULL,&block_fixture.event),EFI_SUCCESS))return false;
	for(block_token_mode mode=BLOCK_TOKEN_POINTER_NULL;mode<BLOCK_TOKEN_MODE_COUNT;mode++){
		unsigned iterations=mode==BLOCK_TOKEN_EVENT?BLOCK_TOKEN_REUSE_ITERATIONS:1;
		for(unsigned attempt=0;attempt<iterations;attempt++){
			/* Re-submit as soon as WaitForEvent consumes completion. No idle
			 * wait may hide an old request retaining the completed token. */
			if(!block_mode(device,mode)||!disk_mode(device,mode))return false;
		}
	}
	if(!initiation_errors(device))return false;
	if(device->marker.slot<BLOCK_READONLY){
		uintn_t bytes=device->marker.block_size*EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS;
		return block_partition_check(device,block_fixture.buffers[BLOCK_BUFFER_WORK].ptr,bytes);
	}
	return true;
}
