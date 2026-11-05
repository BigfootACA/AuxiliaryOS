// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal legacy LZ4 frame decoder for the boot image payload. The
 * uncompressed size is fixed at build time, so no frame terminator or
 * content checksum is needed.
 */

#include "payload.h"

#define LZ4_LEGACY_MAGIC 0x184c2102U

extern const unsigned char payload_start[],payload_end[];
extern unsigned char stack_top[];

static unsigned int read32(const unsigned char*p){
	return (unsigned int)p[0]|((unsigned int)p[1]<<8)|
		((unsigned int)p[2]<<16)|((unsigned int)p[3]<<24);
}

static int lz4_block(const unsigned char**source,const unsigned char*source_end,
	unsigned char**dest,unsigned char*dest_end){
	const unsigned char*src=*source;
	unsigned char*dst=*dest;
	const unsigned char*out_start=(const unsigned char*)STUB_KERNEL_ADDR;
	for(;;){
		unsigned int literal,length,offset;
		if(src>=source_end)return -1;
		unsigned int token=*src++;
		literal=token>>4;
		if(literal==15){
			unsigned int part;
			do{
				if(src>=source_end)return -1;
				part=*src++;
				literal+=part;
			}while(part==255);
		}
		if(literal>(unsigned int)(source_end-src))return -1;
		if(literal>(unsigned int)(dest_end-dst))return -1;
		for(unsigned int i=0;i<literal;i++)dst[i]=src[i];
		src+=literal;
		dst+=literal;
		if(src==source_end)break;
		if(source_end-src<2)return -1;
		offset=(unsigned int)src[0]|((unsigned int)src[1]<<8);
		src+=2;
		if(!offset||offset>(unsigned int)(dst-out_start))return -1;
		length=token&15U;
		if(length==15){
			unsigned int part;
			do{
				if(src>=source_end)return -1;
				part=*src++;
				length+=part;
			}while(part==255);
		}
		length+=4;
		if(length>(unsigned int)(dest_end-dst))return -1;
		const unsigned char*match=dst-offset;
		for(unsigned int i=0;i<length;i++)dst[i]=match[i];
		dst+=length;
	}
	*source=src;
	*dest=dst;
	return 0;
}

int stub_decompress(void){
	const unsigned char*src=payload_start;
	const unsigned char*source_end=payload_end;
	unsigned char*dst=(unsigned char*)STUB_KERNEL_ADDR;
	unsigned char*dest_end=dst+STUB_KERNEL_SIZE;
	if((unsigned int)(source_end-src)<4)return -1;
	if(read32(src)!=LZ4_LEGACY_MAGIC)return -1;
	src+=4;
	while(dst<dest_end){
		unsigned int length;
		if(source_end-src<4)return -2;
		length=read32(src);
		src+=4;
		if(!length)return -2;
		if(length>(unsigned int)(source_end-src))return -2;
		if(lz4_block(&src,src+length,&dst,dest_end))return -3;
	}
	return dst==dest_end?0:-4;
}
