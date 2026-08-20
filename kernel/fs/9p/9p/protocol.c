/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small, bounds-checked 9P2000.L packet codec.
 */

#include"p9-private.h"
#include<limits.h>
#include<string.h>

static uint16_t p9_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t p9_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t p9_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

int p9_packet_append(p9_packet*packet,const void*data,size_t length){
	if(unlikely(
		!packet||(!data&&length)||packet->length>packet->capacity||
		length>packet->capacity-packet->length
	))RET(EOVERFLOW);
	if(length)memcpy(packet->data+packet->length,data,length);
	packet->length+=length;
	return 0;
}

int p9_packet_init(p9_packet*packet,uint8_t*data,size_t capacity,uint8_t type,uint16_t tag){
	if(unlikely(!packet||!data||capacity<7))RET(EINVAL);
	packet->data=data,packet->capacity=capacity,packet->length=7;
	memzero(data,7);
	data[4]=type;
	tag=p9_le16(tag);
	memcpy(data+5,&tag,sizeof(tag));
	return 0;
}

int p9_packet_finish(p9_packet*packet){
	uint32_t size;
	if(unlikely(!packet||packet->length>UINT32_MAX))RET(EOVERFLOW);
	size=p9_le32((uint32_t)packet->length);
	memcpy(packet->data,&size,sizeof(size));
	return 0;
}

int p9_packet_u8(p9_packet*packet,uint8_t value){
	return p9_packet_append(packet,&value,sizeof(value));
}

int p9_packet_u16(p9_packet*packet,uint16_t value){
	value=p9_le16(value);
	return p9_packet_append(packet,&value,sizeof(value));
}

int p9_packet_u32(p9_packet*packet,uint32_t value){
	value=p9_le32(value);
	return p9_packet_append(packet,&value,sizeof(value));
}

int p9_packet_u64(p9_packet*packet,uint64_t value){
	value=p9_le64(value);
	return p9_packet_append(packet,&value,sizeof(value));
}

int p9_packet_string(p9_packet*packet,const char*value){
	size_t length=value?strlen(value):0;
	if(unlikely(length>UINT16_MAX))RET(ENAMETOOLONG);
	CHKRET(p9_packet_u16(packet,(uint16_t)length));
	return p9_packet_append(packet,value,length);
}

static int p9_take(const uint8_t*data,size_t length,size_t*offset,void*out,size_t size){
	if(unlikely(!data||!offset||!out||*offset>length||size>length-*offset))RET(EPROTO);
	memcpy(out,data+*offset,size);
	*offset+=size;
	return 0;
}

int p9_packet_get_u8(const uint8_t*data,size_t length,size_t*offset,uint8_t*out){
	return p9_take(data,length,offset,out,sizeof(*out));
}

int p9_packet_get_u16(const uint8_t*data,size_t length,size_t*offset,uint16_t*out){
	CHKRET(p9_take(data,length,offset,out,sizeof(*out)));
	*out=p9_le16(*out);
	return 0;
}

int p9_packet_get_u32(const uint8_t*data,size_t length,size_t*offset,uint32_t*out){
	CHKRET(p9_take(data,length,offset,out,sizeof(*out)));
	*out=p9_le32(*out);
	return 0;
}

int p9_packet_get_u64(const uint8_t*data,size_t length,size_t*offset,uint64_t*out){
	CHKRET(p9_take(data,length,offset,out,sizeof(*out)));
	*out=p9_le64(*out);
	return 0;
}

int p9_packet_get_qid(const uint8_t*data,size_t length,size_t*offset,p9_qid*out){
	if(unlikely(!out))RET(EINVAL);
	CHKRET(p9_packet_get_u8(data,length,offset,&out->type));
	CHKRET(p9_packet_get_u32(data,length,offset,&out->version));
	return p9_packet_get_u64(data,length,offset,&out->path);
}

int p9_packet_get_string(
	const uint8_t*data,size_t length,size_t*offset,
	const uint8_t**out,size_t*size
){
	uint16_t string_length;
	if(unlikely(!out||!size))RET(EINVAL);
	CHKRET(p9_packet_get_u16(data,length,offset,&string_length));
	if(unlikely(*offset>length||string_length>length-*offset))RET(EPROTO);
	*out=data+*offset,*size=string_length,*offset+=string_length;
	return 0;
}

static bool p9_contains(const uint8_t*text,size_t length,const char*needle){
	size_t needle_length=strlen(needle);
	if(!needle_length||needle_length>length)return false;
	for(size_t i=0;i<=length-needle_length;i++)
		if(!memcmp(text+i,needle,needle_length))return true;
	return false;
}

int p9_packet_error(const uint8_t*data,size_t length){
	uint8_t type;
	size_t offset=7,string_length;
	const uint8_t*string;
	uint32_t error;
	if(unlikely(!data||length<7))return EPROTO;
	type=data[4];
	if(type==P9_RLERROR){
		if(p9_packet_get_u32(data,length,&offset,&error)!=0||!error)return EIO;
		return error>INT_MAX?EIO:(int)error;
	}
	if(type!=P9_RERROR)return 0;
	if(p9_packet_get_string(data,length,&offset,&string,&string_length)!=0)return EPROTO;
	if(p9_contains(string,string_length,"No such file"))return ENOENT;
	if(p9_contains(string,string_length,"Not a directory"))return ENOTDIR;
	if(p9_contains(string,string_length,"Permission denied"))return EACCES;
	if(p9_contains(string,string_length,"File exists"))return EEXIST;
	if(p9_contains(string,string_length,"Is a directory"))return EISDIR;
	if(p9_contains(string,string_length,"Read-only"))return EROFS;
	return EIO;
}
