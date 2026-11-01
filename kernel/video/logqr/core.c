/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<compress.h>
#include<crc.h>
#include"logqr-private.h"

#define LOGQR_MAGIC 0x4652514cU
#define LOGQR_VERSION 1U
#define LOGQR_SCHEME_XOR 1U
#define LOGQR_PRESS_WINDOW_MS 1500U

static uint32_t xorshift32(uint32_t value){
	value^=value<<13;
	value^=value>>17;
	value^=value<<5;
	return value;
}

uint8_t logqr_parity_degree(uint16_t source_count){
	uint8_t degree;
	if(source_count<=2)return 1;
	degree=(uint8_t)MIN((uint16_t)LOGQR_DEGREE_MAX,source_count-2U);
	if(!(degree&1U))degree--;
	return degree;
}

void logqr_select_blocks(uint32_t session,uint16_t parity,uint16_t source_count,
	uint8_t degree,uint16_t*selected
){
	uint16_t used[LOGQR_DEGREE_MAX];
	uint32_t value=session^(0x9e3779b9U*((uint32_t)parity+1U));
	unsigned count=0;
	if(!value)value=0x6d2b79f5U;
	while(count<degree){
		uint16_t block=0;
		bool duplicate;
		for(unsigned attempt=0;attempt<64U;attempt++){
			value=xorshift32(value);
			block=(uint16_t)(value%source_count);
			duplicate=false;
			for(unsigned i=0;i<count;i++)if(used[i]==block){
				duplicate=true;
				break;
			}
			if(!duplicate)break;
		}
		for(;;){
			duplicate=false;
			for(unsigned i=0;i<count;i++)if(used[i]==block){
				duplicate=true;
				break;
			}
			if(!duplicate)break;
			block=(uint16_t)((block+1U)%source_count);
		}
		used[count]=block;
		selected[count++]=block;
	}
}

static void put_le16(uint8_t*buffer,uint16_t value){
	buffer[0]=(uint8_t)value;
	buffer[1]=(uint8_t)(value>>8);
}

static void put_le32(uint8_t*buffer,uint32_t value){
	buffer[0]=(uint8_t)value;
	buffer[1]=(uint8_t)(value>>8);
	buffer[2]=(uint8_t)(value>>16);
	buffer[3]=(uint8_t)(value>>24);
}

int logqr_stream_build(const void*payload,size_t length,uint32_t session,
	logqr_stream*stream
){
	compressor*codec=NULL;
	compressor_options options;
	compressor_io io;
	size_t output_size,blocks_size,source_count,parity_count;
	int r;
	if(!payload||!length||!session||!stream)return EINVAL;
	memzero(stream,sizeof(*stream));
	if(length>SIZE_MAX/2U)return EOVERFLOW;
	output_size=length+length/16U+4096U;
	if(!(stream->compressed=malloc(output_size)))return ENOMEM;
	if(!(codec=compressor_get_by_name("zlib")))r=errno?:ENOTSUP;
	else if((r=compressor_options_init(codec,&options))){}
	else{
		options.output_limit=output_size;
		io=(compressor_io){
			.input=payload,
			.input_size=length,
			.output=stream->compressed,
			.output_size=output_size,
		};
		r=compressor_compress(codec,&options,&io);
		stream->compressed_size=io.output_used;
	}
	if(r)goto fail;
	if(!stream->compressed_size||stream->compressed_size>UINT16_MAX*LOGQR_BLOCK_SIZE){
		r=E2BIG;
		goto fail;
	}
	source_count=(stream->compressed_size+LOGQR_BLOCK_SIZE-1U)/LOGQR_BLOCK_SIZE;
	parity_count=MAX(32U,(unsigned)source_count*2U+8U);
	if(source_count+parity_count>UINT16_MAX){r=E2BIG;goto fail;}
	stream->source_count=(uint16_t)source_count;
	stream->parity_count=(uint16_t)parity_count;
	stream->block_count=stream->source_count+stream->parity_count;
	stream->degree=logqr_parity_degree(stream->source_count);
	stream->session_id=session;
	stream->total_crc32=crc32(payload,length);
	if(!stream->source_count){r=EOVERFLOW;goto fail;}
	blocks_size=(size_t)stream->source_count*LOGQR_BLOCK_SIZE;
	if(!(stream->blocks=calloc(1,blocks_size))){r=ENOMEM;goto fail;}
	memcpy(stream->blocks,stream->compressed,stream->compressed_size);
	return 0;
fail:
	logqr_stream_free(stream);
	return r;
}

void logqr_stream_free(logqr_stream*stream){
	if(!stream)return;
	free(stream->compressed);
	free(stream->blocks);
	memzero(stream,sizeof(*stream));
}

int logqr_frame_build(const logqr_stream*stream,uint16_t index,
	uint8_t*frame,size_t frame_size
){
	const uint8_t*block;
	uint16_t selected[LOGQR_DEGREE_MAX];
	uint8_t parity[LOGQR_BLOCK_SIZE];
	if(!stream||!stream->blocks||!frame)return EINVAL;
	if(frame_size<LOGQR_HEADER_SIZE+LOGQR_BLOCK_SIZE)return ENOSPC;
	if(index>=stream->block_count)return ERANGE;
	if(index<stream->source_count)
		block=stream->blocks+(size_t)index*LOGQR_BLOCK_SIZE;
	else{
		unsigned degree=stream->degree;
		memzero(parity,sizeof(parity));
		logqr_select_blocks(stream->session_id,(uint16_t)(index-stream->source_count),
			stream->source_count,stream->degree,selected);
		for(unsigned i=0;i<degree;i++)
			for(size_t offset=0;offset<LOGQR_BLOCK_SIZE;offset++)
				parity[offset]^=stream->blocks[
					(size_t)selected[i]*LOGQR_BLOCK_SIZE+offset];
		block=parity;
	}
	put_le32(frame+0,LOGQR_MAGIC);
	frame[4]=LOGQR_VERSION;
	frame[5]=LOGQR_HEADER_SIZE;
	frame[6]=LOGQR_SCHEME_XOR;
	frame[7]=stream->degree;
	put_le32(frame+8,stream->session_id);
	put_le16(frame+12,index);
	put_le16(frame+14,stream->block_count);
	put_le16(frame+16,stream->source_count);
	put_le16(frame+18,LOGQR_BLOCK_SIZE);
	put_le32(frame+20,(uint32_t)stream->compressed_size);
	put_le32(frame+24,crc32(block,LOGQR_BLOCK_SIZE));
	put_le32(frame+28,stream->total_crc32);
	memcpy(frame+LOGQR_HEADER_SIZE,block,LOGQR_BLOCK_SIZE);
	return 0;
}

static const char base64url[]=
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

size_t logqr_base64url_encode(const uint8_t*source,size_t length,char*out){
	size_t input=0,output=0;
	while(input+3U<=length){
		uint32_t value=(uint32_t)source[input]<<16|
			(uint32_t)source[input+1]<<8|source[input+2];
		out[output++]=base64url[(value>>18)&0x3fU];
		out[output++]=base64url[(value>>12)&0x3fU];
		out[output++]=base64url[(value>>6)&0x3fU];
		out[output++]=base64url[value&0x3fU];
		input+=3U;
	}
	if(input<length){
		uint32_t value=(uint32_t)source[input]<<16;
		out[output++]=base64url[(value>>18)&0x3fU];
		if(input+1U<length){
			value|=(uint32_t)source[input+1]<<8;
			out[output++]=base64url[(value>>12)&0x3fU];
			out[output++]=base64url[(value>>6)&0x3fU];
		}else out[output++]=base64url[(value>>12)&0x3fU];
	}
	out[output]=0;
	return output;
}

bool logqr_power_event(logqr_power_state*state,uint64_t now_ms,bool pressed,
	bool active,bool*consume,bool*toggle
){
	if(!state||!consume||!toggle)return false;
	*toggle=false;
	if(!pressed){
		*consume=active||state->consume_release;
		state->consume_release=false;
		return *consume;
	}
	if(active){
		*consume=true;
		if(!state->presses||now_ms-state->first_press_ms>LOGQR_PRESS_WINDOW_MS){
			state->first_press_ms=now_ms;
			state->presses=1;
		}else state->presses++;
		if(state->presses>=3U){
			state->presses=0;
			state->first_press_ms=0;
			state->consume_release=true;
			*toggle=true;
		}
		return true;
	}
	if(!state->presses||now_ms-state->first_press_ms>LOGQR_PRESS_WINDOW_MS){
		state->first_press_ms=now_ms;
		state->presses=1;
	}else state->presses++;
	*consume=state->presses>=3U;
	if(*consume){
		state->consume_release=true;
		state->presses=0;
		state->first_press_ms=0;
		*toggle=true;
	}
	return *consume;
}

uint64_t logqr_auto_deadline(uint64_t cap_ms,uint64_t boot_completed_ms){
	if(boot_completed_ms==UINT64_MAX)return cap_ms;
	if(boot_completed_ms>UINT64_MAX-LOGQR_AUTO_DELAY_MS)return cap_ms;
	return MIN(boot_completed_ms+LOGQR_AUTO_DELAY_MS,cap_ms);
}
