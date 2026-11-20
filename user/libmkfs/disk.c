/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<sys/random.h>

static int transfer(mkfs_disk*disk,uint64_t offset,void*buffer,size_t length,
bool writing){
	uint8_t*cursor=buffer;
	if(offset>disk->bytes||length>disk->bytes-offset)return ERANGE;
	while(length){
		ssize_t count=writing?pwrite(disk->fd,cursor,length,offset):
			pread(disk->fd,cursor,length,offset);
		if(count<0&&errno==EINTR)continue;
		if(count<=0)return count<0?errno:EIO;
		cursor+=count,offset+=count,length-=count;
	}
	return 0;
}

int mkfs_read(mkfs_disk*disk,uint64_t offset,void*buffer,size_t length){
	return transfer(disk,offset,buffer,length,false);
}

int mkfs_write(mkfs_disk*disk,uint64_t offset,const void*buffer,size_t length){
	return transfer(disk,offset,(void*)buffer,length,true);
}

int mkfs_zero(mkfs_disk*disk,uint64_t offset,uint64_t length){
	static const uint8_t zeros[16384];
	while(length){
		size_t count=length>sizeof(zeros)?sizeof(zeros):length;
		int error=mkfs_write(disk,offset,zeros,count);
		if(error)return error;
		offset+=count,length-=count;
	}
	return 0;
}

int mkfs_uuid(uint8_t uuid[16]){
	size_t offset=0;
	while(offset<16){
		ssize_t count=getrandom(uuid+offset,16-offset,0);
		if(count<0&&errno==EINTR)continue;
		if(count<=0)return count<0?errno:EIO;
		offset+=count;
	}
	uuid[6]=(uuid[6]&15)|0x40;
	uuid[8]=(uuid[8]&63)|0x80;
	return 0;
}
