/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The gamepad microcontroller's UART protocol; see mcu-gamepad-proto.h. */

#include<defines.h>
#include<string.h>
#include"mcu-gamepad-proto.h"

const uint8_t mcu_header[MCU_HEADER_LENGTH]={0xa5,0xd3,0x5a,0x3d};

/* The report configuration the vendor's input library sends in answer to a hello. */
const uint8_t mcu_report_config_data[MCU_REPORT_CONFIG_LENGTH]={
	0x05,0x01,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x04,
};

static uint8_t mcu_check(const uint8_t*frame,size_t data_length){
	uint8_t check=0;
	for(size_t i=MCU_HEADER_LENGTH;i<8U+data_length;i++)check^=frame[i];
	return check;
}

void mcu_proto_reset(mcu_proto*proto){
	memzero(proto,sizeof(*proto));
	proto->sequence=1;
}

typedef enum{MCU_NEED_MORE,MCU_COMPLETE,MCU_MISMATCH}mcu_state;

/* Where the buffer stands: a frame not yet whole, a whole accepted frame, or a mismatch. */
static mcu_state mcu_examine(const mcu_parser*p,size_t*frame_length){
	const uint8_t*b=p->buffer;
	for(size_t i=0;i<p->filled&&i<MCU_HEADER_LENGTH;i++)if(b[i]!=mcu_header[i])return MCU_MISMATCH;
	if(p->filled<8)return MCU_NEED_MORE;
	unsigned command=b[5],length=b[6]|((unsigned)b[7]<<8);
	/* Only these lengths pass; any other command or length is a mismatch at once. */
	if(!(command==MCU_CMD_CONTROL&&length==1)&&!(command==MCU_CMD_REPORT&&(length==14||length==26)))
		return MCU_MISMATCH;
	if(p->filled<MCU_FRAME_OVERHEAD+length)return MCU_NEED_MORE;
	if(mcu_check(b,length)!=b[8+length])return MCU_MISMATCH;
	if(command==MCU_CMD_CONTROL&&b[8]!=MCU_CONTROL_HELLO&&b[8]!=MCU_CONTROL_ACK)return MCU_MISMATCH;
	*frame_length=MCU_FRAME_OVERHEAD+length;
	return MCU_COMPLETE;
}

/* Whether the bytes from at to the end can still begin a header. */
static bool mcu_header_prefix(const mcu_parser*p,size_t at){
	for(size_t i=0;at+i<p->filled&&i<MCU_HEADER_LENGTH;i++)if(p->buffer[at+i]!=mcu_header[i])return false;
	return true;
}

/* Drop n bytes from the start; what is left starts at the next position that can still begin a header. */
static void mcu_drop(mcu_parser*p,size_t n,uint64_t now_ms){
	size_t at=n;
	while(at<p->filled&&!mcu_header_prefix(p,at))at++;
	memmove(p->buffer,p->buffer+at,p->filled-at);
	p->filled-=at;
	p->started_ms=now_ms;
}

static void mcu_accept(mcu_proto*proto,const uint8_t*b,const mcu_proto_ops*ops,void*ctx,uint64_t now_ms){
	mcu_frame frame={.command=b[5],.sequence=b[4],.length=(uint16_t)(b[6]|(b[7]<<8))};
	memcpy(frame.data,b+8,frame.command==MCU_CMD_REPORT?MCU_REPORT_USED:1U);
	if(frame.command==MCU_CMD_REPORT){
		if(!proto->configured){
			proto->configured=true;
			if(ops->configured)ops->configured(ctx);
		}
		if(ops->report)ops->report(ctx,frame.data);
	}else if(frame.data[0]==MCU_CONTROL_ACK){
		if(!proto->configured){
			proto->configured=true;
			if(ops->configured)ops->configured(ctx);
		}
	}else{
		/* A hello: the MCU starts, or after configuration it reset. */
		proto->configured=false;
		if(proto->answered&&now_ms-proto->answered_ms<MCU_HELLO_INTERVAL_MS)return;
		proto->answered=true,proto->answered_ms=now_ms;
		if(ops->answer)ops->answer(ctx);
	}
}

unsigned mcu_proto_feed(
	mcu_proto*proto,const uint8_t*data,size_t count,uint64_t now_ms,
	const mcu_proto_ops*ops,void*ctx
){
	mcu_parser*p=&proto->parser;
	unsigned bad=0;
	for(size_t i=0;i<count;i++){
		/* A frame still open 20 ms after its first header byte is abandoned like a mismatch. */
		if(p->filled&&now_ms-p->started_ms>MCU_IDLE_TIMEOUT_MS){
			if(p->filled>=MCU_HEADER_LENGTH)bad++;
			mcu_drop(p,1,now_ms);
		}
		if(!p->filled)p->started_ms=now_ms;
		p->buffer[p->filled++]=data[i];
		for(;;){
			size_t length=0;
			mcu_state state=mcu_examine(p,&length);
			if(state==MCU_NEED_MORE)break;
			if(state==MCU_COMPLETE){
				mcu_accept(proto,p->buffer,ops,ctx,now_ms);
				mcu_drop(p,length,now_ms);
				continue;
			}
			if(p->filled>=MCU_HEADER_LENGTH)bad++;
			mcu_drop(p,1,now_ms);
			if(!p->filled)break;
		}
	}
	p->bad+=bad;
	return bad;
}

size_t mcu_build_report_config(mcu_proto*proto,uint8_t frame[MCU_REPORT_CONFIG_FRAME]){
	memcpy(frame,mcu_header,MCU_HEADER_LENGTH);
	frame[4]=proto->sequence;
	proto->sequence=proto->sequence==255U?1U:proto->sequence+1U;
	frame[5]=MCU_CMD_CONTROL;
	frame[6]=MCU_REPORT_CONFIG_LENGTH,frame[7]=0;
	memcpy(frame+8,mcu_report_config_data,MCU_REPORT_CONFIG_LENGTH);
	frame[8+MCU_REPORT_CONFIG_LENGTH]=mcu_check(frame,MCU_REPORT_CONFIG_LENGTH);
	return MCU_REPORT_CONFIG_FRAME;
}

void mcu_report_decode(const uint8_t data[MCU_REPORT_USED],mcu_report*report){
	report->buttons=(uint16_t)((data[0]<<8)|data[1]);
	for(unsigned axis=0;axis<6;axis++)
		report->adc[axis]=(uint16_t)((data[2+2*axis]|(data[3+2*axis]<<8))&MCU_ADC_MAX);
}
