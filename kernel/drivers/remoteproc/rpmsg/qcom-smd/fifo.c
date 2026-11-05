/* SPDX-License-Identifier: GPL-2.0-only */
/* Byte- and word-aligned SMD channel metadata and ring buffers. */

#define TAG "qcom-smd"
#include"qcom-smd.h"

static_assert(sizeof(smd_channel_info)==SMD_INFO_BYTE_SIZE,"byte SMD info layout");
static_assert(sizeof(smd_channel_info_word)==SMD_INFO_WORD_SIZE,"word SMD info layout");
static_assert(sizeof(qcom_smd_alloc_entry)==32,"SMD allocation entry layout");

static uint32_t smd_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void smd_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static void* smd_info_half(qcom_smd_channel*channel,bool tx){
	size_t stride=channel->word?sizeof(smd_channel_info_word):sizeof(smd_channel_info);
	return (uint8_t*)channel->info+(tx?0:stride);
}

static bool smd_info_flag(smd_info_field field){
	return field>=SMD_INFO_FDSR&&field<=SMD_INFO_FBLOCKREADINTR;
}

uint32_t qcom_smd_info_get(
	qcom_smd_channel*channel,bool tx,smd_info_field field
){
	uint8_t*half;
	if(unlikely(!channel||!channel->info))return 0;
	half=smd_info_half(channel,tx);
	if(channel->word){
		smd_channel_info_word*info=(smd_channel_info_word*)half;
		switch(field){
			case SMD_INFO_STATE:return smd_read_le32(&info->state);
			case SMD_INFO_FDSR:return smd_read_le32(&info->fdsr);
			case SMD_INFO_FCTS:return smd_read_le32(&info->fcts);
			case SMD_INFO_FCD:return smd_read_le32(&info->fcd);
			case SMD_INFO_FRI:return smd_read_le32(&info->fri);
			case SMD_INFO_FHEAD:return smd_read_le32(&info->fhead);
			case SMD_INFO_FTAIL:return smd_read_le32(&info->ftail);
			case SMD_INFO_FSTATE:return smd_read_le32(&info->fstate);
			case SMD_INFO_FBLOCKREADINTR:return smd_read_le32(&info->fblockreadintr);
			case SMD_INFO_TAIL:return smd_read_le32(&info->tail);
			case SMD_INFO_HEAD:return smd_read_le32(&info->head);
		}
	}else{
		smd_channel_info*info=(smd_channel_info*)half;
		switch(field){
			case SMD_INFO_STATE:return smd_read_le32(&info->state);
			case SMD_INFO_FDSR:return info->fdsr;
			case SMD_INFO_FCTS:return info->fcts;
			case SMD_INFO_FCD:return info->fcd;
			case SMD_INFO_FRI:return info->fri;
			case SMD_INFO_FHEAD:return info->fhead;
			case SMD_INFO_FTAIL:return info->ftail;
			case SMD_INFO_FSTATE:return info->fstate;
			case SMD_INFO_FBLOCKREADINTR:return info->fblockreadintr;
			case SMD_INFO_TAIL:return smd_read_le32(&info->tail);
			case SMD_INFO_HEAD:return smd_read_le32(&info->head);
		}
	}
	return 0;
}

void qcom_smd_info_set(
	qcom_smd_channel*channel,bool tx,smd_info_field field,uint32_t value
){
	uint8_t*half;
	if(unlikely(!channel||!channel->info))return;
	half=smd_info_half(channel,tx);
	if(channel->word){
		smd_channel_info_word*info=(smd_channel_info_word*)half;
		if(smd_info_flag(field)||field==SMD_INFO_TAIL||field==SMD_INFO_HEAD||field==SMD_INFO_STATE){
			uint32_t*slot=NULL;
			switch(field){
				case SMD_INFO_STATE:slot=&info->state;break;
				case SMD_INFO_FDSR:slot=&info->fdsr;break;
				case SMD_INFO_FCTS:slot=&info->fcts;break;
				case SMD_INFO_FCD:slot=&info->fcd;break;
				case SMD_INFO_FRI:slot=&info->fri;break;
				case SMD_INFO_FHEAD:slot=&info->fhead;break;
				case SMD_INFO_FTAIL:slot=&info->ftail;break;
				case SMD_INFO_FSTATE:slot=&info->fstate;break;
				case SMD_INFO_FBLOCKREADINTR:slot=&info->fblockreadintr;break;
				case SMD_INFO_TAIL:slot=&info->tail;break;
				case SMD_INFO_HEAD:slot=&info->head;break;
			}
			if(slot)smd_write_le32(slot,value);
		}
	}else{
		smd_channel_info*info=(smd_channel_info*)half;
		switch(field){
			case SMD_INFO_STATE:smd_write_le32(&info->state,value);break;
			case SMD_INFO_FDSR:info->fdsr=(uint8_t)value;break;
			case SMD_INFO_FCTS:info->fcts=(uint8_t)value;break;
			case SMD_INFO_FCD:info->fcd=(uint8_t)value;break;
			case SMD_INFO_FRI:info->fri=(uint8_t)value;break;
			case SMD_INFO_FHEAD:info->fhead=(uint8_t)value;break;
			case SMD_INFO_FTAIL:info->ftail=(uint8_t)value;break;
			case SMD_INFO_FSTATE:info->fstate=(uint8_t)value;break;
			case SMD_INFO_FBLOCKREADINTR:info->fblockreadintr=(uint8_t)value;break;
			case SMD_INFO_TAIL:smd_write_le32(&info->tail,value);break;
			case SMD_INFO_HEAD:smd_write_le32(&info->head,value);break;
		}
	}
}

int qcom_smd_info_validate(qcom_smd_channel*channel){
	size_t stride;
	if(unlikely(!channel||!channel->info||!channel->tx_fifo||!channel->rx_fifo||
		channel->tx_fifo==channel->rx_fifo))return EINVAL;
	stride=channel->word?sizeof(smd_channel_info_word):sizeof(smd_channel_info);
	if(channel->info_size<stride*2U)return EOVERFLOW;
	if(channel->fifo_size<QCOM_SMD_PACKET_HEADER_LEN+2U||
		(channel->fifo_size&(channel->fifo_size-1U)))return EINVAL;
	return 0;
}

int qcom_smd_fifo_validate(
	qcom_smd_channel*channel,size_t length,size_t*packet_size
){
	size_t total;
	if(unlikely(!channel||!packet_size||length>channel->fifo_size))return EINVAL;
	if(length>SIZE_MAX-QCOM_SMD_PACKET_HEADER_LEN)return EOVERFLOW;
	total=length+QCOM_SMD_PACKET_HEADER_LEN;
	if(total>=channel->fifo_size)return EINVAL;
	if(channel->word&&(length%sizeof(uint32_t)))return EINVAL;
	*packet_size=total;
	return 0;
}

size_t qcom_smd_fifo_rx_avail(qcom_smd_channel*channel){
	uint32_t head,tail;
	if(unlikely(!channel))return 0;
	head=qcom_smd_info_get(channel,false,SMD_INFO_HEAD);
	tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
	if(head>=channel->fifo_size||tail>=channel->fifo_size)return 0;
	return (head-tail)&(uint32_t)(channel->fifo_size-1U);
}

size_t qcom_smd_fifo_tx_avail(qcom_smd_channel*channel){
	uint32_t head,tail,mask;
	if(unlikely(!channel))return 0;
	mask=(uint32_t)(channel->fifo_size-1U);
	head=qcom_smd_info_get(channel,true,SMD_INFO_HEAD);
	tail=qcom_smd_info_get(channel,true,SMD_INFO_TAIL);
	if(head>=channel->fifo_size||tail>=channel->fifo_size)return 0;
	return mask-((head-tail)&mask);
}

void qcom_smd_fifo_peek(
	qcom_smd_channel*channel,void*data,unsigned offset,size_t length
){
	uint32_t tail;
	size_t first;
	if(unlikely(!channel||!data||!length||offset>=channel->fifo_size||
		length>channel->fifo_size))return;
	tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
	if(tail>=channel->fifo_size)return;
	tail=(tail+offset)&(uint32_t)(channel->fifo_size-1U);
	first=MIN(length,channel->fifo_size-tail);
	memcpy(data,channel->rx_fifo+tail,first);
	if(first<length)memcpy((uint8_t*)data+first,channel->rx_fifo,length-first);
}

void qcom_smd_fifo_advance_rx(qcom_smd_channel*channel,size_t length){
	uint32_t tail;
	tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
	tail=(tail+(uint32_t)length)&(uint32_t)(channel->fifo_size-1U);
	qcom_smd_info_set(channel,false,SMD_INFO_TAIL,tail);
}

void qcom_smd_fifo_write_tx(
	qcom_smd_channel*channel,const void*data,size_t length
){
	uint32_t head;
	size_t first;
	head=qcom_smd_info_get(channel,true,SMD_INFO_HEAD);
	first=MIN(length,channel->fifo_size-head);
	memcpy(channel->tx_fifo+head,data,first);
	if(first<length)memcpy(channel->tx_fifo,(const uint8_t*)data+first,length-first);
	head=(head+(uint32_t)length)&(uint32_t)(channel->fifo_size-1U);
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,head);
}
