/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* El Torito CD-ROM boot images; geometry checked against EDK2 PartitionDxe. */

#include"block-partition-private.h"
#include<kernel/core/initdata.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/storage/block-registry.h>

typedef enum eltorito_layout{
	ELTORITO_SECTOR=2048,
	ELTORITO_DESCRIPTOR_START=16,
	ELTORITO_DESCRIPTOR_LIMIT=256,
	ELTORITO_ENTRY_SIZE=32,
	ELTORITO_CATALOG_BYTES=65536,
	ELTORITO_CATALOG_BLOCK=71,
}eltorito_layout;

typedef enum eltorito_indicator{
	ELTORITO_VALIDATION=1,
	ELTORITO_BOOTABLE=0x88,
	ELTORITO_SECTION=0x90,
	ELTORITO_FINAL_SECTION=0x91,
	ELTORITO_EXTENSION=0x44,
}eltorito_indicator;

typedef enum eltorito_emulation{
	ELTORITO_NO_EMULATION,
	ELTORITO_FLOPPY_1200,
	ELTORITO_FLOPPY_1440,
	ELTORITO_FLOPPY_2880,
	ELTORITO_HARD_DISK,
}eltorito_emulation;

static uint16_t cd_le16(const uint8_t*bytes){
	return (uint16_t)bytes[0]|((uint16_t)bytes[1]<<8);
}

static uint32_t cd_le32(const uint8_t*bytes){
	return (uint32_t)bytes[0]|((uint32_t)bytes[1]<<8)|((uint32_t)bytes[2]<<16)|((uint32_t)bytes[3]<<24);
}

static int cd_read(gendisk*disk,uint64_t block,void*data){
	if(block>UINT64_MAX/(ELTORITO_SECTOR/BLOCK_SECTOR_SIZE))return EOVERFLOW;
	sector_t sector=block*(ELTORITO_SECTOR/BLOCK_SECTOR_SIZE);
	if(sector>disk->capacity||ELTORITO_SECTOR/BLOCK_SECTOR_SIZE>disk->capacity-sector)return EIO;
	return blk_read(disk,sector,data,ELTORITO_SECTOR);
}

static int boot_image(gendisk*disk,const uint8_t*entry,uint32_t boot_entry,uint8_t platform){
	if(entry[0]!=ELTORITO_BOOTABLE)return ENOENT;
	eltorito_emulation type=(eltorito_emulation)(entry[1]&0x0f);
	if(type!=ELTORITO_NO_EMULATION)return ENOTSUP;
	uint64_t start=(uint64_t)cd_le32(entry+8)*(ELTORITO_SECTOR/BLOCK_SECTOR_SIZE);
	uint64_t count=cd_le16(entry+6);
	if(!start||start>=disk->capacity)return EIO;
	unsigned native=disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	sector_t ratio=native/BLOCK_SECTOR_SIZE;
	if(count<2)count=disk->capacity-start;
	else count=(count+ratio-1)/ratio*ratio;
	if(!count||count>disk->capacity-start)return EIO;
	unsigned index=0;
	while(index<BLOCK_MAX_PARTITIONS&&disk->partitions[index])index++;
	if(index==BLOCK_MAX_PARTITIONS)return ENOSPC;
	blk_partition_info info={
		.scheme=BLK_PARTITION_ELTORITO,
		.number=index+1,
		.start_lba=start/ratio,
		.size_lba=count/ratio,
		.boot_entry=boot_entry,
		.boot_platform=platform,
	};
	return blk_partition_add(disk,index,start,count,"El Torito boot image",&info);
}

static int catalog(gendisk*disk,uint32_t location){
	uint8_t*data=malloc(ELTORITO_SECTOR);
	if(!data)return ENOMEM;
	int error=cd_read(disk,location,data);
	if(error)goto out;
	if(data[0]!=ELTORITO_VALIDATION||data[30]!=0x55||data[31]!=0xaa){
		error=EINVAL;
		goto out;
	}
	uint16_t checksum=0;
	for(unsigned offset=0;offset<ELTORITO_ENTRY_SIZE;offset+=2)checksum+=cd_le16(data+offset);
	if(checksum){
		error=EINVAL;
		goto out;
	}
	uint8_t platform=data[1];
	unsigned remaining=0,found=0,boot_entry=0;
	bool final=false;
	uint64_t current=location;
	for(unsigned index=1;index<ELTORITO_CATALOG_BYTES/ELTORITO_ENTRY_SIZE;index++){
		uint64_t block=(uint64_t)location+index*ELTORITO_ENTRY_SIZE/ELTORITO_SECTOR;
		if(block!=current){
			if((error=cd_read(disk,block,data)))goto out;
			current=block;
		}
		const uint8_t*entry=data+(index*ELTORITO_ENTRY_SIZE)%ELTORITO_SECTOR;
		eltorito_indicator indicator=(eltorito_indicator)entry[0];
		if(index>1&&!remaining){
			if(final)break;
			if(indicator!=ELTORITO_SECTION&&indicator!=ELTORITO_FINAL_SECTION)break;
			remaining=cd_le16(entry+2);
			if(!remaining||remaining>ELTORITO_CATALOG_BYTES/ELTORITO_ENTRY_SIZE-index-1){
				error=E2BIG;
				goto out;
			}
			platform=entry[1];
			final=indicator==ELTORITO_FINAL_SECTION;
			continue;
		}
		if(index>1)remaining--;
		if(indicator==ELTORITO_EXTENSION)continue;
		error=boot_image(disk,entry,boot_entry++,platform);
		if(error==EEXIST)error=EIO;
		if(!error)found++;
		else if(error!=ENOENT&&error!=ENOTSUP)goto out;
	}
	error=found?0:ENOENT;
out:
	free(data);
	return error;
}

static int parse(gendisk*disk,const uint8_t*sector,sector_t ratio){
	(void)sector;
	(void)ratio;
	return blk_parse_eltorito(disk);
}

int blk_parse_eltorito(gendisk*disk){
	if(!disk||disk->parent)return EINVAL;
	unsigned native=disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(native<BLOCK_SECTOR_SIZE||native>ELTORITO_SECTOR||ELTORITO_SECTOR%native)return ENOENT;
	uint8_t*descriptor=malloc(ELTORITO_SECTOR);
	if(!descriptor)return ENOMEM;
	uint64_t blocks=disk->capacity/(ELTORITO_SECTOR/BLOCK_SECTOR_SIZE);
	int error=ENOENT;
	for(uint64_t index=ELTORITO_DESCRIPTOR_START;index<MIN(blocks,ELTORITO_DESCRIPTOR_LIMIT);index++){
		if((error=cd_read(disk,index,descriptor)))break;
		if(memcmp(descriptor+1,"CD001",5)||descriptor[6]!=1||descriptor[0]==255){
			error=ENOENT;
			break;
		}
		if(descriptor[0]!=0||memcmp(descriptor+7,"EL TORITO SPECIFICATION",23)){
			error=ENOENT;
			continue;
		}
		error=catalog(disk,cd_le32(descriptor+ELTORITO_CATALOG_BLOCK));
		break;
	}
	free(descriptor);
	return error;
}

static const blk_partition_parser parser={.parse=parse};
INITDATA(eltorito_partition_parser,INITDATA_PARTITION_PARSER,&parser);
