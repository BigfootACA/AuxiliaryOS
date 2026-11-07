/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/soc/qcom/firmware.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/core/board-serial.h>
#include<kernel/fs/filesystem.h>
#include<stdio.h>

int qcom_request_firmware_partitions(const firmware**out,const char*name,device*dev){
	char partition[FILE_NAME_MAX];
	const char*suffix=board_slot_suffix();
	int first=request_firmware_in(out,QCOM_FIRMWARE_PARTITION_DIR,name,dev);
	if(!firmware_missing(first))return first;
	bool unavailable=first==ENXIO||first==ENODEV;
	int length=snprintf(partition,sizeof(partition),"vendor%s",suffix);
	if(length<0||(size_t)length>=sizeof(partition))return ENAMETOOLONG;
	int error=request_firmware_partition(out,partition,"firmware",name,dev);
	if(firmware_missing(error)&&suffix[0]){
		unavailable|=error==ENXIO||error==ENODEV;
		error=request_firmware_partition(out,"vendor","firmware",name,dev);
	}
	if(!firmware_missing(error))return error;
	if(unavailable||error==ENXIO||error==ENODEV)
		return firmware_storage_available()?ENOENT:EPROBE_DEFER;
	/* An absent optional partition cannot turn a missing file into a retry. */
	if(first==ENOENT||first==ENOTDIR||error==ENOENT||error==ENOTDIR)return ENOENT;
	return error;
}
