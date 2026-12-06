/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <crc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "journal.h"

#define INTENT_SIZE 152U
#define INTENT_NAME "userdata-resize.intent"
#define INTENT_TEMP "userdata-resize.intent.new"

static void put_le(uint8_t *bytes,uint64_t value,size_t size){
	for(size_t i=0;i<size;i++)bytes[i]=(uint8_t)(value>>(i*8U));
}

static uint64_t get_le(const uint8_t *bytes,size_t size){
	uint64_t value=0;
	for(size_t i=0;i<size;i++)value|=(uint64_t)bytes[i]<<(i*8U);
	return value;
}

static bool valid_sector(uint32_t size){
	return size>=512&&size<=4096&&!(size&(size-1));
}

static bool valid_intent(const struct userdata_resize_intent *intent){
	const struct userdata_resize_record *record=&intent->record;
	return record->old_size&&record->new_size&&record->old_size!=record->new_size&&
		(unsigned)record->stage<=USERDATA_VERIFIED&&
		(record->stage!=USERDATA_GPT_GROWN||record->new_size>record->old_size)&&
		valid_sector(intent->disk_sector_size)&&valid_sector(intent->dm_sector_size);
}

static void encode(uint8_t *wire,const struct userdata_resize_intent *intent){
	memcpy(wire,"AUXRSZ1\0",8);
	put_le(wire+8,intent->record.stage,4);
	put_le(wire+12,intent->disk_sector_size,4);
	put_le(wire+16,intent->dm_sector_size,4);
	put_le(wire+20,intent->dm_flags,4);
	put_le(wire+24,intent->record.old_size,8);
	put_le(wire+32,intent->record.new_size,8);
	put_le(wire+40,intent->record.old_checkpoint,8);
	put_le(wire+48,intent->record.resized_checkpoint,8);
	put_le(wire+56,intent->start_sector,8);
	put_le(wire+64,intent->iv_offset,8);
	put_le(wire+72,intent->dun_start,8);
	for(unsigned i=0;i<3;i++){
		put_le(wire+80+i*4,intent->old_gpt_crc[i],4);
		put_le(wire+92+i*4,intent->new_gpt_crc[i],4);
	}
	memcpy(wire+104,intent->disk_guid,16);
	memcpy(wire+120,intent->part_guid,16);
	memcpy(wire+136,intent->fs_uuid,16);
}

static void decode(struct userdata_resize_intent *intent,const uint8_t *wire){
	intent->record.stage=get_le(wire+8,4);
	intent->disk_sector_size=get_le(wire+12,4);
	intent->dm_sector_size=get_le(wire+16,4);
	intent->dm_flags=get_le(wire+20,4);
	intent->record.old_size=get_le(wire+24,8);
	intent->record.new_size=get_le(wire+32,8);
	intent->record.old_checkpoint=get_le(wire+40,8);
	intent->record.resized_checkpoint=get_le(wire+48,8);
	intent->start_sector=get_le(wire+56,8);
	intent->iv_offset=get_le(wire+64,8);
	intent->dun_start=get_le(wire+72,8);
	for(unsigned i=0;i<3;i++){
		intent->old_gpt_crc[i]=get_le(wire+80+i*4,4);
		intent->new_gpt_crc[i]=get_le(wire+92+i*4,4);
	}
	memcpy(intent->disk_guid,wire+104,16);
	memcpy(intent->part_guid,wire+120,16);
	memcpy(intent->fs_uuid,wire+136,16);
}

static int file_transfer(int fd,uint8_t *data,size_t size,bool writing){
	while(size){
		ssize_t amount=writing?write(fd,data,size):read(fd,data,size);
		if(amount<0&&errno==EINTR)continue;
		if(amount<=0)return amount<0?errno:EIO;
		data+=amount;
		size-=amount;
	}
	return 0;
}

static int check_directory(int dir){
	struct stat st;
	if(geteuid())return EACCES;
	if(fstat(dir,&st)<0)return errno;
	if(!S_ISDIR(st.st_mode)||st.st_uid||(st.st_mode&0077))return EACCES;
	return 0;
}

int userdata_resize_intent_load(int dir,struct userdata_resize_intent *intent){
	uint8_t wire[INTENT_SIZE+4];
	struct userdata_resize_intent decoded;
	struct stat st;
	if(!intent)return EINVAL;
	int error=check_directory(dir);
	if(error)return error;
	int fd=openat(dir,INTENT_NAME,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
	if(fd<0)return errno;
	if(fstat(fd,&st)<0)error=errno;
	else if(!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&0077)||
		st.st_nlink!=1||st.st_size!=sizeof(wire))error=EUCLEAN;
	else error=file_transfer(fd,wire,sizeof(wire),false);
	close(fd);
	if(error)return error;
	if(memcmp(wire,"AUXRSZ1\0",8)||get_le(wire+INTENT_SIZE,4)!=crc32(wire,INTENT_SIZE))
		return EUCLEAN;
	decode(&decoded,wire);
	if(!valid_intent(&decoded))return EUCLEAN;
	*intent=decoded;
	return 0;
}

int userdata_resize_intent_save(int dir,const struct userdata_resize_intent *intent){
	uint8_t wire[INTENT_SIZE+4];
	if(!intent||!valid_intent(intent))return EINVAL;
	int error=check_directory(dir);
	if(error)return error;
	encode(wire,intent);
	put_le(wire+INTENT_SIZE,crc32(wire,INTENT_SIZE),4);
	if(unlinkat(dir,INTENT_TEMP,0)<0&&errno!=ENOENT)return errno;
	int fd=openat(dir,INTENT_TEMP,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
	if(fd<0)return errno;
	error=file_transfer(fd,wire,sizeof(wire),true);
	if(!error&&fsync(fd)<0)error=errno;
	if(close(fd)<0&&!error)error=errno;
	if(!error&&renameat(dir,INTENT_TEMP,dir,INTENT_NAME)<0)error=errno;
	if(error)unlinkat(dir,INTENT_TEMP,0);
	else if(fsync(dir)<0)error=EUCLEAN;
	return error;
}
