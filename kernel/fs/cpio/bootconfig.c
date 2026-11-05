/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include"cpio-private.h"

static uint32_t bootconfig_u32(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|
		((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}

int initramfs_payload_size(const void*image,size_t size,size_t*payload){
	const uint8_t*data=image;
	static const char magic[]="#BOOTCONFIG\n";
	const size_t footer=sizeof(magic)-1+8;
	if(!data||!payload)return EINVAL;
	*payload=size;
	for(size_t pad=0;pad<4&&size>=footer+pad;pad++){
		size_t end=size-pad,header=end-footer;
		uint32_t length,checksum,sum=0;
		if(pad&&data[end])break;
		if(memcmp(data+end-(sizeof(magic)-1),magic,sizeof(magic)-1))continue;
		length=bootconfig_u32(data+header);
		checksum=bootconfig_u32(data+header+4);
		if(length>32767U||length>header)return EBADMSG;
		for(size_t i=header-length;i<header;i++)sum+=data[i];
		if(sum!=checksum)return EBADMSG;
		*payload=header-length;
		return 0;
	}
	return 0;
}
