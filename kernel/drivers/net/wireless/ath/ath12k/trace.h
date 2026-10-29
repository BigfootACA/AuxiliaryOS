/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_TRACE_H
#define ATH12K_TRACE_H
#include<defines.h>
#include<string.h>

struct ath12k_frame_trace{
	unsigned protocol,operation,ip_protocol;
	uint16_t id,ip_id;
	unsigned sequence;
	uint8_t source[4],destination[4];
};

struct ath12k_trace_budget{uint64_t seen[3];};

static inline bool ath12k_trace_sample(struct ath12k_trace_budget*budget,const struct ath12k_frame_trace*trace){
	unsigned kind=trace->protocol==0x806?0:trace->ip_protocol==1?1:2;
	return ++budget->seen[kind]<=(kind==0?8U:kind==1?32U:16U);
}

static inline unsigned ath12k_trace_be16(const uint8_t*data){return data[0]<<8|data[1];}
static inline unsigned ath12k_trace_le16(const uint8_t*data){return data[0]|data[1]<<8;}

struct ath12k_ba_trace{
	unsigned type,action,tid,window,sequence,status,timeout;
};

static inline bool ath12k_trace_ba(const void*frame,size_t length,struct ath12k_ba_trace*out){
	const uint8_t*data=frame;
	struct ath12k_ba_trace trace={0};
	if(!out)return false;
	*out=trace;
	if(!data||length<2||(data[0]&3)||(data[1]&0x43))return false;
	trace.type=data[0]&0xfc;
	if(trace.type==0x84||trace.type==0x94){
		if(length<20)return false;
		unsigned control=ath12k_trace_le16(data+16);
		if(control&2)return false;
		trace.tid=control>>12,trace.sequence=ath12k_trace_le16(data+18)>>4;
	}else if(trace.type==0xd0){
		if(length<26||data[24]!=3)return false;
		trace.action=data[25];
		if(trace.action<2){
			if(length<33)return false;
			unsigned offset=trace.action?29:27;
			unsigned parameters=ath12k_trace_le16(data+offset);
			trace.tid=(parameters>>2)&15,trace.window=parameters>>6;
			trace.timeout=ath12k_trace_le16(data+offset+2);
			if(trace.action)trace.status=ath12k_trace_le16(data+27);
			else trace.sequence=ath12k_trace_le16(data+31)>>4;
		}else if(trace.action==2){
			if(length<30)return false;
			trace.tid=ath12k_trace_le16(data+26)>>12;
			trace.status=ath12k_trace_le16(data+28);
		}else return false;
	}else return false;
	*out=trace;
	return true;
}

/* Decode public network headers only; never inspect control-port payloads. */
static inline bool ath12k_trace_frame(const void*frame,size_t length,struct ath12k_frame_trace*out){
	const uint8_t*data=frame;
	struct ath12k_frame_trace trace={0};
	if(!out)return false;
	*out=trace;
	if(!data||length<24)return false;
	unsigned type=data[0]&0xfc,header=type==0x88?26:24;
	if((type!=8&&type!=0x88)||(data[1]&3)==3||(data[1]&0x80)||
		length<header+8||memcmp(data+header,"\xaa\xaa\3\0\0\0",6))return false;
	trace.protocol=ath12k_trace_be16(data+header+6);
	data+=header+8,length-=header+8;
	if(trace.protocol==0x806){
		if(length<28||memcmp(data,"\0\1\x08\0\6\4",6))return false;
		trace.operation=ath12k_trace_be16(data+6);
		if(trace.operation!=1&&trace.operation!=2)return false;
		memcpy(trace.source,data+14,4),memcpy(trace.destination,data+24,4);
	}else if(trace.protocol==0x800){
		if(length<20||(data[0]>>4)!=4)return false;
		unsigned ihl=(data[0]&15)*4,total=ath12k_trace_be16(data+2);
		if(ihl<20||total>length||total<ihl||(ath12k_trace_be16(data+6)&0x3fff))return false;
		trace.ip_protocol=data[9],trace.operation=255;
		if(trace.ip_protocol==1){
			if(total<ihl+8)return false;
			trace.operation=data[ihl];
			if((trace.operation==0||trace.operation==8)&&!data[ihl+1])
				trace.id=ath12k_trace_be16(data+ihl+4),trace.sequence=ath12k_trace_be16(data+ihl+6);
		}
		memcpy(trace.source,data+12,4),memcpy(trace.destination,data+16,4);
		trace.ip_id=ath12k_trace_be16(data+4);
	}else return false;
	*out=trace;
	return true;
}
#endif
