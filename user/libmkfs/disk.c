/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<ipcbus.h>
#include<stdio.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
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
	if(disk)disk->dirty=true;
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

int mkfs_target_range(int fd,uint64_t*start,uint64_t*size){
	ipcbus_result*result=calloc(1,sizeof(*result));
	ipcbus_view entries,item,parent;
	struct stat st;
	int64_t view_start,view_size,view_partition;
	int64_t view_major,view_minor;
	bool found=false;
	int bus,error=0;
	if(!start||!size)return EINVAL;
	if(!result)return ENOMEM;
	if(fstat(fd,&st)<0)return errno;
	if(!S_ISBLK(st.st_mode))return ENOTBLK;
	if((bus=ipcbus_create())<0){free(result);return errno;}
	if(ipcbus_call_method(bus,"/kernel/block","BlockListPage",NULL,result)<0){
		error=errno;
		goto done;
	}
	if(result->status<0){
		error=-result->status;
		goto done;
	}
	entries=ipcbus_view_get(result->value,"entries");
	if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY){error=EPROTO;goto done;}
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		item=ipcbus_view_at(entries,i);
		parent=ipcbus_view_get(item,"parent");
		if(!ipcbus_view_string(parent,NULL)||
		   !ipcbus_view_int(ipcbus_view_get(item,"major"),&view_major)||
		   !ipcbus_view_int(ipcbus_view_get(item,"minor"),&view_minor)||
		   !ipcbus_view_int(ipcbus_view_get(item,"partition"),&view_partition)||
		   !ipcbus_view_int(ipcbus_view_get(item,"start_bytes"),&view_start)||
		   !ipcbus_view_int(ipcbus_view_get(item,"size_bytes"),&view_size))continue;
		if(view_major!=(int64_t)major(st.st_rdev)||
		   view_minor!=(int64_t)minor(st.st_rdev)||view_partition<=0||
		   view_start<0||view_size<=0)continue;
		*start=(uint64_t)view_start;
		*size=(uint64_t)view_size;
		found=true;
		break;
	}
	if(!found)error=ENODEV;
done:
	ipcbus_result_release(bus,result);
	ipcbus_destroy(bus);
	free(result);
	return error;
}

static bool target_mounted(int fd){
	struct stat st;
	char line[512];
	unsigned int mount_major,mount_minor;
	FILE*fp;
	if(fstat(fd,&st)<0||!(fp=fopen("/proc/self/mountinfo","r")))return true;
	while(fgets(line,sizeof(line),fp))
		if(sscanf(line,"%*u %*u %u:%u",&mount_major,&mount_minor)==2&&
		   mount_major==major(st.st_rdev)&&mount_minor==minor(st.st_rdev)){
			fclose(fp);
			return true;
		}
	fclose(fp);
	return false;
}

int mkfs_target_validate(int fd,uint64_t start,uint64_t size){
	uint64_t actual_start,actual_size;
	int error;
	if(!size||start>UINT64_MAX-size)return EINVAL;
	if((error=mkfs_target_range(fd,&actual_start,&actual_size)))return error;
	if(actual_start!=start||actual_size!=size)return EINVAL;
	if(target_mounted(fd))return EBUSY;
	return 0;
}

static bool ext4_power_of(uint32_t value,uint32_t base){
	if(!value)return false;
	while(value%base==0)value/=base;
	return value==1;
}

static bool ext4_has_super(bool sparse,uint32_t group){
	return !sparse||group==0||group==1||ext4_power_of(group,3)||
		ext4_power_of(group,5)||ext4_power_of(group,7);
}

static int invalidate_ext4_geometry(mkfs_disk*disk,uint64_t block_size,
uint32_t blocks_per_group,bool sparse){
	uint64_t blocks,groups,offset;
	int error;
	if(!block_size||!blocks_per_group)return EINVAL;
	blocks=disk->bytes/block_size;
	groups=div_up(blocks,blocks_per_group);
	for(uint32_t group=0;group<groups;group++){
		if(!ext4_has_super(sparse,group))continue;
		offset=group?((uint64_t)group*blocks_per_group*block_size):1024U;
		error=mkfs_zero(disk,offset,1024);
		if(error)return error;
	}
	return 0;
}

static int invalidate_ext4(mkfs_disk*disk){
	uint8_t super[1024];
	uint64_t block_size=4096;
	uint32_t blocks_per_group=32768,ro_compat=1;
	int error;
	if(!mkfs_read(disk,1024,super,sizeof(super))&&
	   get16(super+56)==0xef53U){
		uint32_t shift=get32(super+24);
		if(shift<10||shift>16)shift=12;
		block_size=1024ULL<<shift;
		if(get32(super+32))blocks_per_group=get32(super+32);
		ro_compat=get32(super+100);
	}
	error=invalidate_ext4_geometry(disk,block_size,blocks_per_group,
		!!(ro_compat&1U));
	if(error)return error;
	if(block_size!=4096||blocks_per_group!=32768)
		error=invalidate_ext4_geometry(disk,4096,32768,true);
	if(!error&&(block_size!=4096||blocks_per_group!=1024))
		error=invalidate_ext4_geometry(disk,4096,1024,true);
	return error;
}

int mkfs_invalidate(mkfs_disk*disk,enum mkfs_fs_type filesystem){
	uint64_t count;
	int error;
	if(!disk)return EINVAL;
	switch(filesystem){
		case MKFS_FS_EXT4:error=invalidate_ext4(disk);break;
		case MKFS_FS_EXFAT:
			count=(uint64_t)disk->sector*12U;
			error=mkfs_zero(disk,0,count);
			if(!error)error=mkfs_zero(disk,count,count);
			break;
		case MKFS_FS_F2FS:
			error=mkfs_zero(disk,0,4096);
			if(!error)error=mkfs_zero(disk,4096,4096);
			break;
		default:return EINVAL;
	}
	if(!error&&fsync(disk->fd)<0)error=errno;
	return error;
}
