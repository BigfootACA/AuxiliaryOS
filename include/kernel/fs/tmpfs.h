/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_TMPFS_H
#define KERNEL_FS_TMPFS_H

#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/fs/filesystem.h>

extern int tmpfs_create_anon_file(size_t size,file**out);
extern int tmpfs_remove_files_atomic(file*const*files,size_t count);
typedef struct tmpfs_device_spec{
	const char*name;
	file_type type;
	mode_t mode;
	dev_t rdev;
	uid_t uid;
	gid_t gid;
}tmpfs_device_spec;
extern int tmpfs_replace_devices_atomic(file*root,file*const*files,size_t count,
	const tmpfs_device_spec*devices,size_t added);

static inline int tmpfs_offset_to_size(
	uint64_t offset,uint64_t limit,size_t*out
){
	if(!out)return EINVAL;
	if(offset>limit)return EOVERFLOW;
	*out=(size_t)offset;
	return 0;
}

static inline int tmpfs_offset_range_to_size(
	uint64_t offset,size_t length,uint64_t limit,size_t*out
){
	if(!out)return EINVAL;
	if(offset>limit)return EOVERFLOW;
	if(length&&((uint64_t)(length-1)>limit-offset))return EFBIG;
	*out=(size_t)offset;
	return 0;
}

static inline int tmpfs_write_range_to_size(
	uint64_t offset,size_t length,uint64_t limit,size_t*out
){
	if(!out)return EINVAL;
	if(offset>limit)return EOVERFLOW;
	if((uint64_t)length>limit-offset)return EFBIG;
	*out=(size_t)offset;
	return 0;
}

static inline int tmpfs_read_range_to_size(
	uint64_t offset,size_t requested,uint64_t file_size,uint64_t limit,
	size_t*off,size_t*length
){
	uint64_t available;
	if(!off||!length)return EINVAL;
	if(offset>limit)return EOVERFLOW;
	*off=(size_t)offset;
	if(offset>=file_size){
		*length=0;
		return 0;
	}
	available=file_size-offset;
	*length=available<requested?(size_t)available:requested;
	return tmpfs_offset_range_to_size(offset,*length,limit,off);
}

#endif
