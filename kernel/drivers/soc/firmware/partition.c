/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/firmware/firmware.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/block-registry.h>
#include<stdio.h>
#include<stdlib.h>

int request_firmware_partition(const firmware**out,const char*partition,
	const char*directory,const char*name,device*dev){
	fs_driver**drivers=NULL;
	gendisk*disk;
	size_t count=0,total=0;
	char path[FILE_PATH_MAX];
	int error,probe_error=0;
	if(!out)return EINVAL;
	*out=NULL;
	if(!partition||!partition[0]||!directory||!name)return EINVAL;
	if(!(disk=blk_disk_get_by_partlabel(partition)))return ENXIO;
	if((error=fs_driver_snapshot(NULL,0,&count,&total)))goto out;
	if(total>SIZE_MAX/sizeof(*drivers)){error=EOVERFLOW;goto out;}
	if(total&&!(drivers=calloc(total,sizeof(*drivers)))){error=ENOMEM;goto out;}
	if((error=fs_driver_snapshot(drivers,total,&count,&total)))goto out;
	if(count<total){error=EAGAIN;goto out;}
	error=ENOTSUP;
	for(size_t i=0;i<count;i++){
		fs_driver*driver=drivers[i];
		bool match=false;
		if(!driver->requires_device||!driver->fs_mount||!driver->fs_probe)continue;
		if((error=driver->fs_probe(disk,&match))){
			if(!probe_error)probe_error=error;
			continue;
		}
		if(!match){error=ENOTSUP;continue;}
		int length=snprintf(path,sizeof(path),"%s://[block:partlabel:%s]/%s",
			driver->name,partition,directory);
		if(length<0||(size_t)length>=sizeof(path)){error=ENAMETOOLONG;goto out;}
		error=request_firmware_in(out,path,name,dev);
		goto out;
	}
	if(probe_error)error=probe_error;
out:
	free(drivers);
	blk_disk_put(disk);
	return error;
}
