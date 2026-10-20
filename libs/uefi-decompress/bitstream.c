/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c)2006-2019, Intel Corporation. All rights reserved.
 * Portions copyright (c)2008-2009, Apple Inc. All rights reserved.
 * Adapted from EDK2 BaseUefiDecompressLib FillBuf/GetBits with bounded IO. */

#include"decompress-private.h"

static uint8_t source_byte(uefi_decode_state*state){
	if(state->input_at>=state->compressed)return 0;
	if(state->input_at-state->cache_at>=state->cache_size){
		state->cache_at=state->input_at;
		state->cache_size=state->compressed-state->input_at;
		if(state->cache_size>sizeof(state->input))state->cache_size=sizeof(state->input);
		int error=state->io.read_source(state->io.context,8+state->input_at,state->input,state->cache_size);
		if(error){
			state->error=error;
			return 0;
		}
	}
	return state->input[state->input_at++-state->cache_at];
}

void uefi_decode_fill(uefi_decode_state*state,unsigned count){
	state->bits=(uint32_t)((uint64_t)state->bits<<count);
	while(count>state->sub_count){
		count-=state->sub_count;
		state->bits|=(uint32_t)((uint64_t)state->sub_bits<<count);
		state->sub_bits=source_byte(state);
		state->sub_count=8;
	}
	state->sub_count-=count;
	state->bits|=state->sub_bits>>state->sub_count;
}

void uefi_decode_drop(uefi_decode_state*state,unsigned count){
	if(state->error)return;
	if(count>UEFI_DECODE_BITS||state->consumed+count>(uint64_t)state->compressed*8){
		state->error=EINVAL;
		return;
	}
	state->consumed+=count;
	uefi_decode_fill(state,count);
}

uint32_t uefi_decode_bits(uefi_decode_state*state,unsigned count){
	if(!count||state->error)return 0;
	if(count>UEFI_DECODE_BITS){
		state->error=EINVAL;
		return 0;
	}
	uint32_t value=state->bits>>(UEFI_DECODE_BITS-count);
	uefi_decode_drop(state,count);
	return value;
}
