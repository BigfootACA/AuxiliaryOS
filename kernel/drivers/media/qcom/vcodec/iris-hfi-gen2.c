// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include"vcodec.h"

#define HFI_PROP_IMAGE_VERSION 0x03000001
#define HFI_HOST_FLAGS_INTR_REQUIRED 1U
#define HFI_HOST_FLAGS_RESPONSE_REQUIRED 2U
#define HFI_HOST_FLAGS_GET_PROPERTY 8U

struct iris_hfi_header{
	uint32_t size,session_id,header_id,reserved[4],num_packets;
};

struct iris_hfi_packet{
	uint32_t size,type,flags,payload_info,port,packet_id,reserved[2];
};

int iris_hfi_gen2_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	struct{
		struct iris_hfi_header hdr;
		struct iris_hfi_packet pkt;
	}cmd={
		.hdr={.size=sizeof(cmd),.header_id=header_id,.num_packets=1},
		.pkt={.size=sizeof(cmd.pkt),.type=HFI_PROP_IMAGE_VERSION,.packet_id=packet_id,
		      .flags=HFI_HOST_FLAGS_GET_PROPERTY|HFI_HOST_FLAGS_RESPONSE_REQUIRED|HFI_HOST_FLAGS_INTR_REQUIRED},
	};
	if(!buf)return EINVAL;
	if(size<sizeof(cmd))return ENOSPC;
	memcpy(buf,&cmd,sizeof(cmd));
	return 0;
}
