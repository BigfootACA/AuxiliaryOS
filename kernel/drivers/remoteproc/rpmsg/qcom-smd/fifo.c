/* SPDX-License-Identifier: GPL-2.0-only */
/* Byte- and word-aligned SMD channel metadata and ring buffers. */

#define TAG "qcom-smd"
#include"qcom-smd.h"
#include<endian.h>
#include<kernel/mm/mmio.h>

static_assert(sizeof(smd_channel_info)==SMD_INFO_BYTE_SIZE,"byte SMD info layout");
static_assert(sizeof(smd_channel_info_word)==SMD_INFO_WORD_SIZE,"word SMD info layout");
static_assert(sizeof(qcom_smd_alloc_entry)==32,"SMD allocation entry layout");

static uint32_t smd_read_le32(const void*pointer){
	return le32toh(mmio_read32((void*)pointer));
}

static void smd_write_le32(void*pointer,uint32_t value){
	mmio_write32(pointer,htole32(value));
}

static void smd_copy_from_fifo(void*target,const void*source,size_t length,bool word){
	uint8_t*output=target;
	const uint8_t*input=source;
	for(size_t offset=0;offset<length;offset+=word?sizeof(uint32_t):1U){
		if(word){
			uint32_t value=mmio_read32((void*)(input+offset));
			memcpy(output+offset,&value,sizeof(value));
		}else output[offset]=mmio_read8((void*)(input+offset));
	}
}

static void smd_copy_to_fifo(void*target,const void*source,size_t length,bool word){
	uint8_t*output=target;
	const uint8_t*input=source;
	for(size_t offset=0;offset<length;offset+=word?sizeof(uint32_t):1U){
		if(word){
			uint32_t value;
			memcpy(&value,input+offset,sizeof(value));
			mmio_write32(output+offset,value);
		}else mmio_write8(output+offset,input[offset]);
	}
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
			case SMD_INFO_FDSR:return mmio_read8(&info->fdsr);
			case SMD_INFO_FCTS:return mmio_read8(&info->fcts);
			case SMD_INFO_FCD:return mmio_read8(&info->fcd);
			case SMD_INFO_FRI:return mmio_read8(&info->fri);
			case SMD_INFO_FHEAD:return mmio_read8(&info->fhead);
			case SMD_INFO_FTAIL:return mmio_read8(&info->ftail);
			case SMD_INFO_FSTATE:return mmio_read8(&info->fstate);
			case SMD_INFO_FBLOCKREADINTR:return mmio_read8(&info->fblockreadintr);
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
			case SMD_INFO_FDSR:mmio_write8(&info->fdsr,(uint8_t)value);break;
			case SMD_INFO_FCTS:mmio_write8(&info->fcts,(uint8_t)value);break;
			case SMD_INFO_FCD:mmio_write8(&info->fcd,(uint8_t)value);break;
			case SMD_INFO_FRI:mmio_write8(&info->fri,(uint8_t)value);break;
			case SMD_INFO_FHEAD:mmio_write8(&info->fhead,(uint8_t)value);break;
			case SMD_INFO_FTAIL:mmio_write8(&info->ftail,(uint8_t)value);break;
			case SMD_INFO_FSTATE:mmio_write8(&info->fstate,(uint8_t)value);break;
			case SMD_INFO_FBLOCKREADINTR:mmio_write8(&info->fblockreadintr,(uint8_t)value);break;
			case SMD_INFO_TAIL:smd_write_le32(&info->tail,value);break;
			case SMD_INFO_HEAD:smd_write_le32(&info->head,value);break;
		}
	}
}

int qcom_smd_info_validate(qcom_smd_channel*channel){
	size_t stride;
	if(unlikely(!channel||!channel->info||!channel->tx_fifo||!channel->rx_fifo||
		channel->tx_fifo==channel->rx_fifo))return EINVAL;
	if((uintptr_t)channel->info%sizeof(uint32_t)||
		(channel->word&&((uintptr_t)channel->tx_fifo%sizeof(uint32_t)||
		(uintptr_t)channel->rx_fifo%sizeof(uint32_t))))return EINVAL;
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
	if(head>=channel->fifo_size||tail>=channel->fifo_size||
		(channel->word&&((head|tail)%sizeof(uint32_t))))return 0;
	return (head-tail)&(uint32_t)(channel->fifo_size-1U);
}

size_t qcom_smd_fifo_tx_avail(qcom_smd_channel*channel){
	uint32_t head,tail,mask;
	if(unlikely(!channel))return 0;
	mask=(uint32_t)(channel->fifo_size-1U);
	head=qcom_smd_info_get(channel,true,SMD_INFO_HEAD);
	tail=qcom_smd_info_get(channel,true,SMD_INFO_TAIL);
	if(head>=channel->fifo_size||tail>=channel->fifo_size||
		(channel->word&&((head|tail)%sizeof(uint32_t))))return 0;
	return mask-((head-tail)&mask);
}

void qcom_smd_fifo_peek(
	qcom_smd_channel*channel,void*data,unsigned offset,size_t length
){
	uint32_t tail;
	size_t first;
	if(unlikely(!channel||!data||!length||offset>=channel->fifo_size||
		length>channel->fifo_size))return;
	if(channel->word&&((offset|length)%sizeof(uint32_t)))return;
	tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
	if(tail>=channel->fifo_size||(channel->word&&tail%sizeof(uint32_t)))return;
	tail=(tail+offset)&(uint32_t)(channel->fifo_size-1U);
	first=MIN(length,channel->fifo_size-tail);
	smd_copy_from_fifo(data,channel->rx_fifo+tail,first,channel->word);
	if(first<length)smd_copy_from_fifo((uint8_t*)data+first,channel->rx_fifo,length-first,channel->word);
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
	if(head>=channel->fifo_size||(channel->word&&((head|length)%sizeof(uint32_t))))return;
	first=MIN(length,channel->fifo_size-head);
	smd_copy_to_fifo(channel->tx_fifo+head,data,first,channel->word);
	if(first<length)smd_copy_to_fifo(channel->tx_fifo,(const uint8_t*)data+first,length-first,channel->word);
	head=(head+(uint32_t)length)&(uint32_t)(channel->fifo_size-1U);
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,head);
}
