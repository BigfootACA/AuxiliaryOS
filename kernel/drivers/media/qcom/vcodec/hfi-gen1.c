// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include"vcodec.h"
#include"hfi-gen1.h"

int venus_hfi_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	struct{
		uint32_t size,type,num_properties,property;
	}pkt={sizeof(pkt),HFI1_CMD_SYS_GET_PROPERTY,1,HFI1_PROPERTY_SYS_IMAGE_VERSION};
	(void)header_id;
	(void)packet_id;
	if(!buf)return EINVAL;
	if(size<sizeof(pkt))return ENOSPC;
	memcpy(buf,&pkt,sizeof(pkt));
	return 0;
}

int hfi1_check_msg(const void*pkt,size_t bytes){
	const hfi1_pkt_hdr*hdr=pkt;
	if(!pkt)return EINVAL;
	if(bytes<sizeof(*hdr)||hdr->size!=bytes)return EPROTO;
	/* Event notifications and session messages carry their session id right after the header. */
	if(hdr->type>=HFI1_MSG_EVENT_NOTIFY&&bytes<sizeof(hfi1_session_hdr))return EPROTO;
	return 0;
}
