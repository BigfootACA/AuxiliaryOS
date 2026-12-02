/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

/* Qualcomm Android keeps the factory address here, most significant byte first. */
static const char*const vendor_address_files[]={
	"ext4://[block:partlabel:persist]/bluetooth/.bt_nv.bin",
};

bool bt_address_from_bytes(const uint8_t*data,size_t length,char out[18]){
	static const uint8_t none[6];
	static const uint8_t all[6]={0xff,0xff,0xff,0xff,0xff,0xff};
	if(!data||length!=6)return false;
	if(!memcmp(data,none,6))return false;
	if(!memcmp(data,all,6))return false;
	/* A public address never has the group bit set. */
	if(data[0]&1)return false;
	snprintf(out,18,"%02X:%02X:%02X:%02X:%02X:%02X",
		data[0],data[1],data[2],data[3],data[4],data[5]);
	return true;
}

bool bt_vendor_address(char out[18]){
	for(size_t i=0;i<sizeof(vendor_address_files)/sizeof(*vendor_address_files);i++){
		uint8_t data[7];
		int fd=open(vendor_address_files[i],O_RDONLY|O_CLOEXEC);
		if(fd<0)continue;
		ssize_t length=read(fd,data,sizeof(data));
		close(fd);
		if(length>0&&bt_address_from_bytes(data,(size_t)length,out))return true;
	}
	return false;
}
