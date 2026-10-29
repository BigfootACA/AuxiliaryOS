/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c)2006-2019, Intel Corporation. All rights reserved.
 * Portions copyright (c)2008-2009, Apple Inc. All rights reserved.
 * Adapted from EDK2 BaseUefiDecompressLib Decode/UefiTianoDecompress/GetInfo. */

#include"decompress-private.h"

size_t uefi_decompress_scratch_size(void){
	return sizeof(uefi_decode_state)+_Alignof(uefi_decode_state)-1;
}

static uint32_t little32(const uint8_t*bytes){
	return (uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
}

int uefi_decompress_info(const uint8_t header[8],size_t source_size,size_t*destination_size){
	if(!header||!destination_size||source_size<8)return EINVAL;
	if(little32(header)>source_size-8)return EINVAL;
	*destination_size=little32(header+4);
	return 0;
}

static void flush(uefi_decode_state*state){
	if(state->error||!state->pending)return;
	state->error=state->io.write_destination(state->io.context,state->output_at-state->pending,state->output,state->pending);
	state->pending=0;
}

static void match(uefi_decode_state*state,unsigned length){
	unsigned value=uefi_decode_symbol(state,UEFI_DECODE_POSITIONS,state->position_length,8,state->position_table);
	uint32_t position=value;
	if(value>1)position=(UINT32_C(1)<<(value-1))+uefi_decode_bits(state,value-1);
	if(state->error)return;
	if(position>=state->output_at||length>state->original-state->output_at){
		state->error=EINVAL;
		return;
	}
	flush(state);
	size_t distance=(size_t)position+1;
	while(length&&!state->error){
		size_t count=length<sizeof(state->output)?length:sizeof(state->output);
		size_t read=count<distance?count:distance;
		state->error=state->io.read_destination(state->io.context,state->output_at-distance,state->output,read);
		if(state->error)return;
		for(size_t i=read;i<count;i++)state->output[i]=state->output[i-distance];
		state->error=state->io.write_destination(state->io.context,state->output_at,state->output,count);
		state->output_at+=count;
		length-=count;
	}
}

int uefi_decompress_run(
	const uefi_decompress_io*io,size_t source_size,size_t destination_size,
	uefi_compression_format format,void*scratch,size_t scratch_size
){
	if(!io||!io->read_source||!io->read_destination||!io->write_destination||!scratch)return EINVAL;
	uefi_decompress_io callbacks=*io;
	if(format!=UEFI_COMPRESSION&&format!=TIANO_COMPRESSION)return EINVAL;
	uintptr_t base=(uintptr_t)scratch,mask=_Alignof(uefi_decode_state)-1;
	if(base>UINTPTR_MAX-mask)return EINVAL;
	uintptr_t aligned=(base+mask)&~mask;
	size_t skipped=aligned-base;
	if(skipped>scratch_size||scratch_size-skipped<sizeof(uefi_decode_state))return EINVAL;
	uint8_t header[8];
	if(source_size<sizeof(header))return EINVAL;
	int error=callbacks.read_source(callbacks.context,0,header,sizeof(header));
	if(error)return error;
	size_t size=0;
	if(uefi_decompress_info(header,source_size,&size)||size>destination_size)return EINVAL;
	uefi_decode_state*state=(void*)aligned;
	memset(state,0,sizeof(*state));
	state->io=callbacks;
	state->compressed=little32(header);
	state->original=size;
	state->position_bits=format==UEFI_COMPRESSION?4:5;
	uefi_decode_fill(state,UEFI_DECODE_BITS);
	while(state->output_at<state->original&&!state->error){
		unsigned value=uefi_decode_character(state);
		if(state->error)break;
		if(value<256){
			state->output[state->pending++]=value;
			state->output_at++;
			if(state->pending==sizeof(state->output))flush(state);
		}else match(state,value-253);
	}
	flush(state);
	return state->error;
}
