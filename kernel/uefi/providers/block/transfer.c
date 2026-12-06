/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"

#define EFI_BLOCK_TRANSFER_BYTES (128U*1024U)

efi_status efi_block_errno(int error){
	switch(error){
		case 0:return EFI_SUCCESS;
		case ENOMEM:case ENOSPC:case EAGAIN:return EFI_OUT_OF_RESOURCES;
		case EROFS:case EBUSY:return EFI_WRITE_PROTECTED;
		case ENODEV:case ENOMEDIUM:return EFI_NO_MEDIA;
		case ESTALE:return EFI_MEDIA_CHANGED;
		case ECANCELED:return EFI_ABORTED;
		case ETIMEDOUT:return EFI_TIMEOUT;
		case EINVAL:case EFAULT:case EOVERFLOW:case ERANGE:return EFI_INVALID_PARAMETER;
		case ENOTSUP:return EFI_UNSUPPORTED;
		default:return EFI_DEVICE_ERROR;
	}
}

static bool request_cancelled(efi_block_request*request){
	return __atomic_load_n(&request->cancelled,__ATOMIC_ACQUIRE)||!efi_event_live(request->domain);
}

efi_status efi_block_transfer(efi_block_request*request){
	gendisk*disk=request->disk;
	blk_disk_record record;
	if(request_cancelled(request))return EFI_ABORTED;
	int r=blk_disk_record_get(disk,&record);
	if(r)return efi_block_errno(r);
	if(!record.media_present)return EFI_NO_MEDIA;
	if(record.generation!=request->generation)return EFI_MEDIA_CHANGED;
	if(request->action==EFI_MEDIA_RESET)return efi_block_errno(blk_reset(disk,request->extended));
	if(request->action==EFI_MEDIA_FLUSH)return efi_block_errno(blk_flush(disk));
	if(!request->size)return EFI_SUCCESS;
	if(!request->block_size||request->block_size%BLOCK_SECTOR_SIZE)return EFI_DEVICE_ERROR;
	bool write=request->action==EFI_MEDIA_WRITE;
	bool took_lock=false;
	if(write&&(r=blk_raw_write_begin_owner(
		disk,request,request,&took_lock
	)))return efi_block_errno(r);
	size_t capacity=MAX((size_t)request->block_size,MIN(request->size,(size_t)EFI_BLOCK_TRANSFER_BYTES));
	capacity=capacity/request->block_size*request->block_size;
	void*bounce=memalign(MAX(request->io_align,sizeof(uintn_t)),capacity);
	if(!bounce){
		r=ENOMEM;
		goto done;
	}
	size_t completed=0;
	while(completed<request->size){
		if(request_cancelled(request)){
			r=ECANCELED;
			break;
		}
		if(!blk_disk_media_present(disk)){
			r=ENOMEDIUM;
			break;
		}
		if(blk_disk_media_generation(disk)!=request->generation){
			r=ESTALE;
			break;
		}
		uint64_t at=request->offset+completed;
		size_t inside=at%request->block_size;
		size_t remaining=request->size-completed;
		size_t length=MIN(remaining,(size_t)request->block_size-inside),transfer=request->block_size;
		if(!inside&&remaining>=request->block_size){
			length=MIN(remaining,capacity);
			length-=length%request->block_size;
			transfer=length;
		}
		sector_t sector=(at-inside)/BLOCK_SECTOR_SIZE;
		if(!write||inside||length<request->block_size){
			r=blk_read(disk,sector,bounce,transfer);
			if(r)break;
		}
		if(write){
			r=mm_copy_from_user(request->domain->mm,(uint8_t*)bounce+inside,request->buffer+completed,length);
			if(!r&&request_cancelled(request))r=ECANCELED;
			if(!r)r=blk_write_owner_unprotected(disk,sector,bounce,transfer,request,
				blk_raw_write_is_unprotected(disk,request));
		}else r=mm_copy_to_user(request->domain->mm,request->buffer+completed,(uint8_t*)bounce+inside,length);
		if(r)break;
		if(blk_disk_media_generation(disk)!=request->generation){
			r=ESTALE;
			break;
		}
		completed+=length;
	}
	free(bounce);
done:
	if(write)blk_raw_write_end_owner(disk,request,request,took_lock);
	return efi_block_errno(r);
}
