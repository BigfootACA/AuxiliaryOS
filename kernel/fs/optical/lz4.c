/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * LZ4 block decoder (https://github.com/lz4/lz4/blob/dev/doc/lz4_Block_format.md).
 * Decoding stops when the output is full, like LZ4_decompress_safe_partial(),
 * so a caller can ask for just the part of a cluster it needs; every read is
 * bounds-checked against both buffers.
 */

#include"optical.h"

#define LZ4_MIN_MATCH 4U

static int lz4_length(const uint8_t**input,const uint8_t*end,size_t*length){
	uint8_t byte;
	do{
		if(*input>=end)return EIO;
		byte=*(*input)++;
		if(*length>SIZE_MAX-byte)return EIO;
		*length+=byte;
	}while(byte==255U);
	return 0;
}

int optical_lz4_decompress(const uint8_t*input,size_t input_size,uint8_t*output,size_t capacity,size_t*produced){
	const uint8_t*end=input+input_size;
	size_t out=0;
	int r;
	if(!input||!output||!produced)return EINVAL;
	*produced=0;
	while(input<end&&out<capacity){
		uint8_t token=*input++;
		size_t literals=token>>4,match=token&15U,offset,copy;
		if(literals==15U&&(r=lz4_length(&input,end,&literals)))return r;
		if(literals>(size_t)(end-input))return EIO;
		copy=MIN(literals,capacity-out);
		memcpy(output+out,input,copy);
		out+=copy;
		input+=literals;
		/* The last sequence carries literals only. */
		if(input==end||out==capacity)break;
		if(end-input<2)return EIO;
		offset=(size_t)input[0]|(size_t)input[1]<<8;
		input+=2;
		if(!offset||offset>out)return EIO;
		if(match==15U&&(r=lz4_length(&input,end,&match)))return r;
		if(match>SIZE_MAX-LZ4_MIN_MATCH)return EIO;
		match+=LZ4_MIN_MATCH;
		copy=MIN(match,capacity-out);
		/* Matches may overlap their own output, so copy forward bytewise. */
		for(size_t i=0;i<copy;i++)output[out+i]=output[out+i-offset];
		out+=copy;
	}
	*produced=out;
	return 0;
}
