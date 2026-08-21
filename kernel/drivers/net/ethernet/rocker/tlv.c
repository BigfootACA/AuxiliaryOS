/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rocker command and packet TLV encoding adapted from Linux rocker_tlv.h.
 */

#define TAG "rocker-tlv"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include"rocker-private.h"

#define ROCKER_TLV_HEADER_SIZE sizeof(rocker_tlv)
#define ROCKER_TLV_ALIGN_SIZE 8U

static size_t rocker_tlv_align(size_t length){
	return (length+ROCKER_TLV_ALIGN_SIZE-1U)&~(ROCKER_TLV_ALIGN_SIZE-1U);
}

static bool rocker_tlv_valid(const rocker_tlv*tlv,size_t remaining){
	if(remaining<ROCKER_TLV_HEADER_SIZE||tlv->len<ROCKER_TLV_HEADER_SIZE)
		return false;
	return tlv->len<=remaining&&rocker_tlv_align(tlv->len)<=remaining;
}

int rocker_tlv_put(
	rocker_tlv_cursor*cursor,uint32_t type,const void*data,size_t length
){
	rocker_tlv*tlv;
	size_t total;
	if(unlikely(!cursor||(!data&&length)))RET(EINVAL);
	if(unlikely(length>UINT16_MAX-ROCKER_TLV_HEADER_SIZE))RET(EOVERFLOW);
	total=rocker_tlv_align(ROCKER_TLV_HEADER_SIZE+length);
	if(unlikely(total>cursor->capacity-cursor->length))RET(EMSGSIZE);
	tlv=(rocker_tlv*)(cursor->data+cursor->length);
	tlv->type=type;
	tlv->len=(uint16_t)(ROCKER_TLV_HEADER_SIZE+length);
	tlv->reserved=0;
	if(length)memcpy((uint8_t*)tlv+ROCKER_TLV_HEADER_SIZE,data,length);
	if(total>ROCKER_TLV_HEADER_SIZE+length)
		memzero((uint8_t*)tlv+ROCKER_TLV_HEADER_SIZE+length,total-(ROCKER_TLV_HEADER_SIZE+length));
	cursor->length+=total;
	return 0;
}

size_t rocker_tlv_nest_start(rocker_tlv_cursor*cursor,uint32_t type){
	size_t offset;
	if(unlikely(!cursor))return SIZE_MAX;
	offset=cursor->length;
	if(rocker_tlv_put(cursor,type,NULL,0))return SIZE_MAX;
	return offset;
}

int rocker_tlv_nest_end(rocker_tlv_cursor*cursor,size_t offset){
	rocker_tlv*tlv;
	if(unlikely(!cursor||offset>cursor->length||
		cursor->length-offset<ROCKER_TLV_HEADER_SIZE||
		cursor->length-offset>UINT16_MAX))RET(EINVAL);
	tlv=(rocker_tlv*)(cursor->data+offset);
	tlv->len=(uint16_t)(cursor->length-offset);
	return 0;
}

const rocker_tlv*rocker_tlv_find(
	const void*data,size_t length,uint32_t type
){
	const uint8_t*cursor=data;
	const rocker_tlv*tlv;
	size_t remaining=length;
	if(unlikely(!data&&length))return NULL;
	while(remaining>=ROCKER_TLV_HEADER_SIZE){
		tlv=(const rocker_tlv*)cursor;
		if(!rocker_tlv_valid(tlv,remaining))return NULL;
		if(tlv->type==type)return tlv;
		cursor+=rocker_tlv_align(tlv->len);
		remaining-=rocker_tlv_align(tlv->len);
	}
	return NULL;
}

const rocker_tlv*rocker_tlv_find_nested(
	const rocker_tlv*parent,uint32_t type
){
	if(unlikely(!parent))return NULL;
	return rocker_tlv_find(
		rocker_tlv_payload(parent),rocker_tlv_payload_length(parent),type
	);
}

size_t rocker_tlv_payload_length(const rocker_tlv*tlv){
	if(unlikely(!tlv||tlv->len<ROCKER_TLV_HEADER_SIZE))return 0;
	return tlv->len-ROCKER_TLV_HEADER_SIZE;
}

const void*rocker_tlv_payload(const rocker_tlv*tlv){
	return tlv?(const uint8_t*)tlv+ROCKER_TLV_HEADER_SIZE:NULL;
}

uint8_t rocker_tlv_get_u8(const rocker_tlv*tlv){
	uint8_t value=0;
	if(tlv&&rocker_tlv_payload_length(tlv)>=sizeof(value))memcpy(&value,rocker_tlv_payload(tlv),sizeof(value));
	return value;
}

uint16_t rocker_tlv_get_u16(const rocker_tlv*tlv){
	uint16_t value=0;
	if(tlv&&rocker_tlv_payload_length(tlv)>=sizeof(value))memcpy(&value,rocker_tlv_payload(tlv),sizeof(value));
	return value;
}

uint32_t rocker_tlv_get_u32(const rocker_tlv*tlv){
	uint32_t value=0;
	if(tlv&&rocker_tlv_payload_length(tlv)>=sizeof(value))memcpy(&value,rocker_tlv_payload(tlv),sizeof(value));
	return value;
}

uint64_t rocker_tlv_get_u64(const rocker_tlv*tlv){
	uint64_t value=0;
	if(tlv&&rocker_tlv_payload_length(tlv)>=sizeof(value))memcpy(&value,rocker_tlv_payload(tlv),sizeof(value));
	return value;
}
