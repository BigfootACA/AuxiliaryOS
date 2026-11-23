/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"optical-test.h"
#include"../../../fs/erofs/erofs.h"

#define BLOCK 4096U

/* One repeated literal and a match, followed by the five final LZ4 literals. */
static void repeated_block(uint8_t*block,uint8_t value){
	uint8_t encoded[32],*p=encoded;
	*p++=0x1f;
	*p++=value;
	*p++=1;
	*p++=0;
	unsigned extra=BLOCK-1-5-19;
	while(extra>=255){*p++=255;extra-=255;}
	*p++=(uint8_t)extra;
	*p++=0x50;
	memset(p,value,5);
	p+=5;
	memcpy(block+BLOCK-(p-encoded),encoded,p-encoded);
}

void optical_test_erofs(optical_fixture*f){
	memset(f->data,0,f->size);
	uint8_t*sb=f->data+EROFS_SUPER_OFFSET,*root=f->data+2*BLOCK;
	uint8_t*zip=root+2*EROFS_SLOT_SIZE,*tail=root+6*EROFS_SLOT_SIZE;
	uint8_t*directory=f->data+3*BLOCK;
	optical_test_le32(sb,EROFS_MAGIC);
	sb[12]=12;
	optical_test_le32(sb+36,f->size/BLOCK);
	optical_test_le32(sb+40,2);
	optical_test_le32(sb+80,EROFS_INCOMPAT_LZ4_0PADDING);
	optical_test_le16(root+4,S_IFDIR|0555);
	optical_test_le32(root+8,31);
	optical_test_le32(root+16,3);
	optical_test_le64(directory,2);
	optical_test_le16(directory+8,24);
	optical_test_le64(directory+12,6);
	optical_test_le16(directory+20,27);
	memcpy(directory+24,"lz4tail",7);
	optical_test_le16(zip,EROFS_COMPRESSED_FULL<<1);
	optical_test_le16(zip+4,S_IFREG|0444);
	optical_test_le32(zip+8,2*BLOCK);
	optical_test_le32(zip+16,2);
	for(unsigned i=0;i<2;i++){
		uint8_t*entry=zip+48+8*i;
		optical_test_le16(entry,EROFS_LCLUSTER_HEAD1);
		optical_test_le32(entry+4,8+i);
		repeated_block(f->data+(8+i)*BLOCK,'A'+i);
	}
	optical_test_le16(tail,EROFS_FLAT_INLINE<<1);
	optical_test_le16(tail+4,S_IFREG|0444);
	optical_test_le32(tail+8,5);
	memcpy(tail+32,"hello",5);
}
