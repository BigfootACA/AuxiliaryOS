/* SPDX-License-Identifier: GPL-2.0-only */
#include<string.h>
#include<errno.h>
#include<stdio.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/fs/filesystem.h>

int qca_get_firmware_url(char*out,size_t size,const char*name){
	const char*base;
	int length;
	if(!out||!size||!name||!*name)return EINVAL;
	if(name[0]=='/'||strstr(name,"://")){
		if(strlcpy(out,name,size)>=size)return ENAMETOOLONG;
		return 0;
	}
	if(strstr(name,".."))return EINVAL;
	base=strrchr(name,'/');
	base=base?base+1:name;
	if(!*base||!strcmp(base,".")||!strcmp(base,".."))return EINVAL;
	length=snprintf(out,size,"%s/%s",QCA_FIRMWARE_PARTITION_DIR,base);
	return length<0||(size_t)length>=size?ENAMETOOLONG:0;
}

int qca_request_firmware(const firmware**out,const char*name,device*dev){
	char path[1024];
	int r;
	if(!out||!name||!*name)return EINVAL;
	if((r=qca_get_firmware_url(path,sizeof(path),name)))return r;
	return request_firmware(out,path,dev);
}
