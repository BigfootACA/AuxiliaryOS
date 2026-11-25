// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include"vcodec.h"

#define HFI_CMD_SYS_GET_PROPERTY 0x10006
#define HFI_PROPERTY_SYS_IMAGE_VERSION 6

int venus_hfi_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	struct{
		uint32_t size,type,num_properties,property;
	}pkt={sizeof(pkt),HFI_CMD_SYS_GET_PROPERTY,1,HFI_PROPERTY_SYS_IMAGE_VERSION};
	(void)header_id;
	(void)packet_id;
	if(!buf)return EINVAL;
	if(size<sizeof(pkt))return ENOSPC;
	memcpy(buf,&pkt,sizeof(pkt));
	return 0;
}
