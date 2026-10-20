/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c)2006-2019, Intel Corporation. All rights reserved.
 * Portions copyright (c)2008-2009, Apple Inc. All rights reserved.
 * Adapted from EDK2 BaseUefiDecompressLib MakeTable/ReadPTLen/ReadCLen/DecodeC. */

#include"decompress-private.h"

int uefi_decode_table(uefi_decode_state*state,unsigned symbols,const uint8_t*length,unsigned width,uint16_t*table){
	unsigned counts[17]={0};
	uint32_t start[17]={0},total=0;
	if(!symbols||symbols>UEFI_DECODE_CODES||!width||width>12)return EINVAL;
	for(unsigned i=0;i<symbols;i++){
		if(length[i]>16)return EINVAL;
		counts[length[i]]++;
	}
	for(unsigned i=1;i<=16;i++){
		start[i]=total;
		total+=(uint32_t)counts[i]<<(16-i);
		if(total>UINT32_C(65536))return EINVAL;
	}
	if(total!=UINT32_C(65536))return EINVAL;
	memset(table,0,((size_t)1<<width)*sizeof(*table));
	unsigned available=symbols;
	for(unsigned symbol=0;symbol<symbols;symbol++){
		unsigned bits=length[symbol];
		if(!bits)continue;
		uint32_t code=start[bits];
		start[bits]+=UINT32_C(1)<<(16-bits);
		unsigned index=code>>(16-width);
		if(bits<=width){
			unsigned count=1U<<(width-bits);
			if(index+count>(1U<<width))return EINVAL;
			for(unsigned i=0;i<count;i++)table[index+i]=symbol;
		}else{
			uint16_t*slot=table+index;
			for(unsigned depth=width;depth<bits;depth++){
				if(!*slot){
					if(available>=UEFI_DECODE_NODES)return EINVAL;
					state->left[available]=state->right[available]=0;
					*slot=available++;
				}
				if(*slot<symbols||*slot>=UEFI_DECODE_NODES)return EINVAL;
				slot=code&(1U<<(15-depth))?&state->right[*slot]:&state->left[*slot];
			}
			*slot=symbol;
		}
	}
	return 0;
}

unsigned uefi_decode_symbol(uefi_decode_state*state,unsigned symbols,const uint8_t*length,unsigned width,const uint16_t*table){
	unsigned value=table[state->bits>>(UEFI_DECODE_BITS-width)],depth=width;
	while(value>=symbols&&!state->error){
		if(value>=UEFI_DECODE_NODES||depth>=16){
			state->error=EINVAL;
			return 0;
		}
		bool right=state->bits&(UINT32_C(1)<<(31-depth));
		value=right?state->right[value]:state->left[value];
		depth++;
	}
	if(value>=symbols||length[value]>16){
		state->error=EINVAL;
		return 0;
	}
	uefi_decode_drop(state,length[value]);
	return value;
}

void uefi_decode_position_lengths(uefi_decode_state*state,unsigned symbols,unsigned bits,unsigned special){
	unsigned number=uefi_decode_bits(state,bits);
	if(number>symbols){
		state->error=EINVAL;
		return;
	}
	memset(state->position_length,0,sizeof(state->position_length));
	if(!number){
		unsigned value=uefi_decode_bits(state,bits);
		if(value>=symbols)state->error=EINVAL;
		else for(unsigned i=0;i<256;i++)state->position_table[i]=value;
		return;
	}
	for(unsigned i=0;i<number&&!state->error;){
		unsigned length=state->bits>>29;
		if(length==7){
			uint32_t mask=UINT32_C(1)<<28;
			while(mask&&(mask&state->bits)&&length<=16)length++,mask>>=1;
		}
		if(length>16){
			state->error=EINVAL;
			return;
		}
		uefi_decode_drop(state,length<7?3:length-3);
		state->position_length[i++]=length;
		if(i==special){
			unsigned zeroes=uefi_decode_bits(state,2);
			if(zeroes>symbols-i){
				state->error=EINVAL;
				return;
			}
			i+=zeroes;
		}
	}
	if(!state->error)state->error=uefi_decode_table(state,symbols,state->position_length,8,state->position_table);
}

static void character_lengths(uefi_decode_state*state){
	unsigned number=uefi_decode_bits(state,9);
	if(number>UEFI_DECODE_CODES){
		state->error=EINVAL;
		return;
	}
	memset(state->code_length,0,sizeof(state->code_length));
	if(!number){
		unsigned value=uefi_decode_bits(state,9);
		if(value>=UEFI_DECODE_CODES)state->error=EINVAL;
		else for(unsigned i=0;i<4096;i++)state->code_table[i]=value;
		return;
	}
	for(unsigned i=0;i<number&&!state->error;){
		unsigned value=uefi_decode_symbol(state,UEFI_DECODE_EXTRA,state->position_length,8,state->position_table);
		if(value<=2){
			unsigned count=value==0?1:value==1?uefi_decode_bits(state,4)+3:uefi_decode_bits(state,9)+20;
			if(count>UEFI_DECODE_CODES-i){
				state->error=EINVAL;
				return;
			}
			i+=count;
		}else state->code_length[i++]=value-2;
	}
	if(!state->error)state->error=uefi_decode_table(state,UEFI_DECODE_CODES,state->code_length,12,state->code_table);
}

unsigned uefi_decode_character(uefi_decode_state*state){
	if(!state->block){
		state->block=uefi_decode_bits(state,16);
		uefi_decode_position_lengths(state,UEFI_DECODE_EXTRA,5,3);
		if(!state->error)character_lengths(state);
		if(!state->error)uefi_decode_position_lengths(state,UEFI_DECODE_POSITIONS,state->position_bits,UINT32_MAX);
	}
	state->block--;
	if(state->error)return 0;
	return uefi_decode_symbol(state,UEFI_DECODE_CODES,state->code_length,12,state->code_table);
}
