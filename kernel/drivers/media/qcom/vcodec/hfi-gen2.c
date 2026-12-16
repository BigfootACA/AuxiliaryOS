// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include"vcodec.h"
#include"hfi-gen2.h"

int iris_hfi_gen2_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	struct{
		hfi2_header hdr;
		hfi2_packet pkt;
	}cmd={
		.hdr={.size=sizeof(cmd),.header_id=header_id,.num_packets=1},
		.pkt={.size=sizeof(cmd.pkt),.type=HFI2_PROP_IMAGE_VERSION,.packet_id=packet_id,
		      .flags=HFI2_HOST_GET_PROPERTY|HFI2_HOST_RESPONSE_REQUIRED|HFI2_HOST_INTR_REQUIRED},
	};
	if(!buf)return EINVAL;
	if(size<sizeof(cmd))return ENOSPC;
	memcpy(buf,&cmd,sizeof(cmd));
	return 0;
}

int hfi2_check_msg(const void*msg,size_t bytes){
	const hfi2_header*hdr=msg;
	const uint8_t*p=msg;
	size_t at=sizeof(*hdr);
	uint32_t count=0;
	if(!msg)return EINVAL;
	if(bytes<sizeof(*hdr)||hdr->size!=bytes)return EPROTO;
	while(at<bytes){
		const hfi2_packet*pkt=(const hfi2_packet*)(p+at);
		if(bytes-at<sizeof(*pkt)||pkt->size<sizeof(*pkt)||pkt->size%4||pkt->size>bytes-at)return EPROTO;
		at+=pkt->size;
		count++;
	}
	return count==hdr->num_packets?0:EPROTO;
}

const hfi2_packet*hfi2_packet_at(const void*msg,size_t bytes,size_t*offset){
	const hfi2_packet*pkt;
	if(!msg||!offset||*offset<sizeof(hfi2_header)||*offset>=bytes||bytes-*offset<sizeof(*pkt))return NULL;
	pkt=(const hfi2_packet*)((const uint8_t*)msg+*offset);
	*offset+=pkt->size;
	return pkt;
}
