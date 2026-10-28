/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical.h"
#include<kernel/crypt/crypto.h>

int optical_probe_read(void*source,uint64_t offset,void*data,size_t length){
	gendisk*disk=source;
	if(!disk)return ENODEV;
	if(disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE)return EOVERFLOW;
	optical_super super={
		.disk=disk,
		.bytes=disk->capacity*BLOCK_SECTOR_SIZE,
		.generation=blk_disk_media_generation(disk),
	};
	return optical_read(&super,offset,data,length);
}

int optical_check_media(optical_super*super){
	if(!super||!super->disk)return EINVAL;
	if(!blk_disk_media_present(super->disk))return ENOMEDIUM;
	if(super->generation&&super->generation!=blk_disk_media_generation(super->disk))return ESTALE;
	return 0;
}

int optical_read(optical_super*super,uint64_t offset,void*data,size_t length){
	if(!super||(!data&&length))return EINVAL;
	if(offset>super->bytes||length>super->bytes-offset)return EIO;
	int error=optical_check_media(super);
	if(error||!length)return error;
	unsigned block=super->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE||block>65536U)return EINVAL;
	uint8_t*bounce=NULL;
	size_t done=0;
	while(done<length){
		uint64_t current=offset+done,base=current/block*block;
		size_t inside=(size_t)(current-base),part;
		if(!inside&&(part=(length-done)/block*block)){
			/* Keep requests bounded for backends with finite scatter lists. */
			part=MIN(part,128U*1024U/block*block);
			error=blk_read(super->disk,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,part);
		}else{
			if(!bounce&&(bounce=malloc(block))==NULL){
				error=ENOMEM;
				break;
			}
			if(base>super->bytes||block>super->bytes-base){
				error=EIO;
				break;
			}
			part=MIN(length-done,block-inside);
			error=blk_read(super->disk,base/BLOCK_SECTOR_SIZE,bounce,block);
			if(!error)memcpy((uint8_t*)data+done,bounce+inside,part);
		}
		if(error)break;
		done+=part;
	}
	if(bounce)crypto_memzero(bounce,block);
	free(bounce);
	if(!error)error=optical_check_media(super);
	return error;
}
