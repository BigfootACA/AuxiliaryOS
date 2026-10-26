/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/usb/usb.h>
#include"ncm.h"

typedef struct ncm_nth16{
	uint32_t signature;
	uint16_t header_length;
	uint16_t sequence;
	uint16_t block_length;
	uint16_t ndp_index;
}cdecl_attr_packed ncm_nth16;

typedef struct ncm_ndp16{
	uint32_t signature;
	uint16_t length;
	uint16_t next_index;
	uint16_t datagram_index;
	uint16_t datagram_length;
	uint16_t terminator_index;
	uint16_t terminator_length;
}cdecl_attr_packed ncm_ndp16;

static_assert(sizeof(ncm_nth16)==12,"CDC NCM NTH16 size mismatch");
static_assert(sizeof(ncm_ndp16)==16,"CDC NCM NDP16 size mismatch");

int cdc_ncm_build_ntb(
	cdc_ncm_state*state,const void*frame,size_t frame_length,size_t*ntb_length
){
	ncm_nth16*nth;
	ncm_ndp16*ndp;
	size_t data_index=sizeof(*nth);
	size_t ndp_index,total;
	if(unlikely(!state||!frame||!ntb_length||frame_length<ETH_HLEN||frame_length>CDC_NCM_MAX_FRAME))return EINVAL;
	ndp_index=round_up(data_index+frame_length,4U);
	total=ndp_index+sizeof(*ndp);
	if(total>sizeof(state->in_buffer)||total>UINT16_MAX||
		total>__atomic_load_n(&state->ntb_input_size,__ATOMIC_ACQUIRE))return EMSGSIZE;
	memzero(state->in_buffer,total);
	nth=(ncm_nth16*)state->in_buffer;
	nth->signature=usb_cpu_to_le32(CDC_NCM_NTH16_SIGNATURE);
	nth->header_length=usb_cpu_to_le16(sizeof(*nth));
	nth->sequence=usb_cpu_to_le16(state->sequence++);
	nth->block_length=usb_cpu_to_le16((uint16_t)total);
	nth->ndp_index=usb_cpu_to_le16((uint16_t)ndp_index);
	memcpy(state->in_buffer+data_index,frame,frame_length);
	ndp=(ncm_ndp16*)(state->in_buffer+ndp_index);
	ndp->signature=usb_cpu_to_le32(CDC_NCM_NDP16_SIGNATURE);
	ndp->length=usb_cpu_to_le16(sizeof(*ndp));
	ndp->next_index=0;
	ndp->datagram_index=usb_cpu_to_le16((uint16_t)data_index);
	ndp->datagram_length=usb_cpu_to_le16((uint16_t)frame_length);
	ndp->terminator_index=0;
	ndp->terminator_length=0;
	*ntb_length=total;
	return 0;
}

int cdc_ncm_receive_ntb(cdc_ncm_state*state,const void*buffer,size_t length){
	const uint8_t*bytes=buffer;
	const ncm_nth16*nth;
	const uint8_t*ndp;
	uint16_t block_length,ndp_index,ndp_length;
	int first=0;
	if(unlikely(!state||!buffer||length<sizeof(*nth)))return EINVAL;
	nth=(const ncm_nth16*)buffer;
	if(usb_get_le32(&nth->signature)!=CDC_NCM_NTH16_SIGNATURE||usb_get_le16(&nth->header_length)!=sizeof(*nth))return EPROTO;
	block_length=usb_get_le16(&nth->block_length);
	ndp_index=usb_get_le16(&nth->ndp_index);
	if(block_length>length||block_length<sizeof(*nth)||ndp_index>block_length||block_length-ndp_index<8U)return EPROTO;
	ndp=bytes+ndp_index;
	if(usb_get_le32(ndp)!=CDC_NCM_NDP16_SIGNATURE)return EPROTO;
	ndp_length=usb_get_le16(ndp+4U);
	if(ndp_length<12U||ndp_length>block_length-ndp_index||(ndp_length&3U))return EPROTO;
	for(size_t position=8U;position+4U<=ndp_length;position+=4U){
		uint16_t data_index=usb_get_le16(ndp+position);
		uint16_t data_length=usb_get_le16(ndp+position+2U);
		if(!data_index&&!data_length)break;
		if(!data_index||data_length<ETH_HLEN||data_index>block_length||data_length>block_length-data_index){
			if(!first)first=EPROTO;
			continue;
		}
		/* Delivery errors apply to this datagram, not the NTB framing. */
		(void)ethernet_receive(state->netdev,bytes+data_index,data_length);
	}
	return first;
}
