/* SPDX-License-Identifier: GPL-2.0-only */
/* QTEE object wire format, based on Linux drivers/tee/qcomtee. */
#include"qcom-qtee.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

uint32_t qcom_qtee_read32(const void*buffer){
	const uint8_t*p=buffer;
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

void qcom_qtee_write32(void*buffer,uint32_t value){
	uint8_t*p=buffer;
	for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(value>>(8U*i));
}

static unsigned arg_count(uint32_t counts){
	return (counts&15U)+((counts>>4)&15U)+((counts>>8)&15U)+((counts>>12)&15U);
}

static size_t payload_start(size_t header,uint32_t counts){
	return (header+8U*arg_count(counts)+7U)&~(size_t)7U;
}

static bool fits(size_t offset,size_t length,size_t size){
	return offset<=size&&length<=size-offset;
}

int qcom_qtee_encode(void*buffer,size_t size,uint32_t object,uint32_t op,const qcom_qtee_arg*args,uint32_t counts){
	uint8_t*p=buffer;
	unsigned buffers=(counts&15U)+((counts>>4)&15U);
	unsigned input_objects=(counts>>8)&15U;
	size_t offset=payload_start(12,counts);
	if(!buffer||size>UINT32_MAX||counts>>16||op>>16||!object||(object&QCOM_QTEE_NS_BIT))return EINVAL;
	if((arg_count(counts)&&!args)||offset>size)return EINVAL;
	for(unsigned i=0;i<buffers;i++){
		if((args[i].size&&!args[i].data)||!fits(offset,args[i].size,size))return E2BIG;
		offset+=(args[i].size+7U)&~(size_t)7U;
		if(offset>size)return E2BIG;
	}
	for(unsigned i=buffers;i<buffers+input_objects;i++)
		if(args[i].object&QCOM_QTEE_NS_BIT)return EINVAL;
	memset(buffer,0,size);
	qcom_qtee_write32(p,object);
	qcom_qtee_write32(p+4,op);
	qcom_qtee_write32(p+8,counts);
	offset=payload_start(12,counts);
	for(unsigned i=0;i<buffers;i++){
		qcom_qtee_write32(p+12+8U*i,(uint32_t)offset);
		qcom_qtee_write32(p+16+8U*i,(uint32_t)args[i].size);
		if(i<(counts&15U)&&args[i].size)memcpy(p+offset,args[i].data,args[i].size);
		offset+=(args[i].size+7U)&~(size_t)7U;
	}
	for(unsigned i=buffers;i<buffers+input_objects;i++)qcom_qtee_write32(p+12+8U*i,args[i].object);
	return 0;
}

int qcom_qtee_decode(const void*buffer,size_t size,uint32_t object,uint32_t op,qcom_qtee_arg*args,uint32_t counts){
	const uint8_t*p=buffer;
	unsigned ib=counts&15U,ob=(counts>>4)&15U,io=(counts>>8)&15U;
	size_t offset=payload_start(12,counts);
	if(!buffer||size>UINT32_MAX||counts>>16||offset>size||(arg_count(counts)&&!args))return EINVAL;
	if(qcom_qtee_read32(p)!=object||qcom_qtee_read32(p+4)!=op||qcom_qtee_read32(p+8)!=counts)return EPROTO;
	/* Validate every argument before exposing output to the caller. */
	for(unsigned i=0;i<ib+ob;i++){
		size_t length=qcom_qtee_read32(p+16+8U*i);
		if(args[i].size&&!args[i].data)return EINVAL;
		if(!fits(offset,args[i].size,size)||length>args[i].size||qcom_qtee_read32(p+12+8U*i)!=offset)return EPROTO;
		if(i<ib&&length!=args[i].size)return EPROTO;
		offset+=(args[i].size+7U)&~(size_t)7U;
		if(offset>size)return EPROTO;
	}
	for(unsigned i=ib+ob;i<arg_count(counts);i++){
		uint32_t id=qcom_qtee_read32(p+12+8U*i);
		if(i<ib+ob+io){if(id!=args[i].object)return EPROTO;}else if(id&QCOM_QTEE_NS_BIT)return EPROTO;
	}
	for(unsigned i=ib;i<ib+ob;i++){
		size_t length=qcom_qtee_read32(p+16+8U*i);
		if(length)memcpy(args[i].data,p+qcom_qtee_read32(p+12+8U*i),length);
		args[i].size=length;
	}
	for(unsigned i=ib+ob+io;i<arg_count(counts);i++)args[i].object=qcom_qtee_read32(p+12+8U*i);
	return 0;
}

int qcom_qtee_callback_validate(const void*buffer,size_t size,uint32_t*value){
	const uint8_t*p=buffer;
	uint32_t counts;
	unsigned buffers;
	size_t start;
	if(!buffer||!value||size<16)return EPROTO;
	if(!(qcom_qtee_read32(p+4)&QCOM_QTEE_NS_BIT)||qcom_qtee_read32(p+8)>>16)return EPROTO;
	counts=qcom_qtee_read32(p+12);
	start=payload_start(16,counts);
	if(counts>>16||start>size)return EPROTO;
	buffers=(counts&15U)+((counts>>4)&15U);
	for(unsigned i=0;i<buffers;i++){
		size_t offset=qcom_qtee_read32(p+16+8U*i),length=qcom_qtee_read32(p+20+8U*i);
		if(offset<start||(offset&7U)||!fits(offset,length,size))return EPROTO;
	}
	*value=counts;
	return 0;
}

int qcom_qtee_refuse_callback(void*buffer,size_t size){
	uint8_t*p=buffer;
	uint32_t counts;
	unsigned ib,ob,io,oo;
	int r=qcom_qtee_callback_validate(buffer,size,&counts);
	if(r)return r;
	ib=counts&15U,ob=(counts>>4)&15U,io=(counts>>8)&15U,oo=(counts>>12)&15U;
	for(unsigned i=ib;i<ib+ob;i++){
		memset(p+qcom_qtee_read32(p+16+8U*i),0,qcom_qtee_read32(p+20+8U*i));
		qcom_qtee_write32(p+20+8U*i,0);
	}
	for(unsigned i=ib+ob+io;i<ib+ob+io+oo;i++)memset(p+16+8U*i,0,8);
	qcom_qtee_write32(p,(uint32_t)QCOM_QTEE_UNAVAILABLE);
	return 0;
}
