/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical-test.h"

void optical_test_udf_tag(uint8_t*data,uint16_t kind,uint32_t block,size_t size){
	optical_test_le16(data,kind);
	optical_test_le16(data+2,2);
	data[4]=0;
	data[5]=0;
	optical_test_le16(data+6,1);
	optical_test_le16(data+10,(uint16_t)(size-16));
	optical_test_le32(data+12,block);
	uint16_t crc=0;
	for(size_t i=16;i<size;i++){
		crc^=(uint16_t)data[i]<<8;
		for(unsigned bit=0;bit<8;bit++)crc=(uint16_t)((crc<<1)^((crc&0x8000)?0x1021:0));
	}
	optical_test_le16(data+8,crc);
	uint8_t checksum=0;
	for(size_t i=0;i<16;i++)if(i!=4)checksum+=data[i];
	data[4]=checksum;
}

static uint8_t*partition_block(optical_fixture*fixture,unsigned block){
	return fixture->data+(OPTICAL_TEST_PARTITION+block)*OPTICAL_TEST_BLOCK;
}

static void long_ad(uint8_t*data,uint32_t block,uint32_t bytes){
	optical_test_le32(data,bytes);
	optical_test_le32(data+4,block);
	optical_test_le16(data+8,0);
}

static void timestamp(uint8_t*data){
	optical_test_le16(data,0x1000);
	optical_test_le16(data+2,2024);
	data[4]=2;
	data[5]=29;
	data[6]=12;
}

static size_t identifier(uint8_t*data,uint32_t inode,uint8_t flags,const uint8_t*name,size_t length){
	size_t size=(38+length+3)&~(size_t)3;
	memzero(data,size);
	optical_test_le16(data+16,1);
	data[18]=flags;
	data[19]=(uint8_t)length;
	long_ad(data+20,inode,OPTICAL_TEST_BLOCK);
	if(length)memcpy(data+38,name,length);
	optical_test_udf_tag(data,257,2,size);
	return size;
}

static void inode(uint8_t*data,uint32_t block,uint8_t kind,unsigned allocation,uint64_t size,unsigned bytes){
	optical_test_le16(data+20,4);
	optical_test_le16(data+24,1);
	data[27]=kind;
	optical_test_le16(data+34,(uint16_t)(allocation|0x40U));
	optical_test_le32(data+36,1001);
	optical_test_le32(data+40,1002);
	optical_test_le32(data+44,0x14a5);
	optical_test_le16(data+48,1);
	optical_test_le64(data+56,size);
	optical_test_le64(data+64,2);
	timestamp(data+72);
	timestamp(data+84);
	timestamp(data+96);
	optical_test_le64(data+160,block+16);
	optical_test_le32(data+172,bytes);
}

void optical_test_udf(optical_fixture*fixture){
	memzero(fixture->data,fixture->size);
	uint8_t*data=fixture->data+16*OPTICAL_TEST_BLOCK;
	memcpy(data+1,"BEA01",5);
	data[6]=1;
	data+=OPTICAL_TEST_BLOCK;
	memcpy(data+1,"NSR02",5);
	data[6]=1;
	data+=OPTICAL_TEST_BLOCK;
	memcpy(data+1,"TEA01",5);
	data[6]=1;
	data=fixture->data+256*OPTICAL_TEST_BLOCK;
	optical_test_le32(data+16,3*OPTICAL_TEST_BLOCK);
	optical_test_le32(data+20,257);
	optical_test_le32(data+24,3*OPTICAL_TEST_BLOCK);
	optical_test_le32(data+28,257);
	optical_test_udf_tag(data,2,256,512);
	data=fixture->data+257*OPTICAL_TEST_BLOCK;
	optical_test_le32(data+16,1);
	optical_test_le16(data+22,0);
	memcpy(data+25,"+NSR02",6);
	optical_test_le32(data+184,1);
	optical_test_le32(data+188,OPTICAL_TEST_PARTITION);
	optical_test_le32(data+192,OPTICAL_TEST_BLOCKS-OPTICAL_TEST_PARTITION);
	optical_test_udf_tag(data,5,257,512);
	data=fixture->data+258*OPTICAL_TEST_BLOCK;
	optical_test_le32(data+16,2);
	data[84]=8;
	memcpy(data+85,"OPTICAL",7);
	data[211]=8;
	optical_test_le32(data+212,OPTICAL_TEST_BLOCK);
	long_ad(data+248,0,OPTICAL_TEST_BLOCK);
	optical_test_le32(data+264,6);
	optical_test_le32(data+268,1);
	data[440]=1;
	data[441]=6;
	optical_test_le16(data+442,1);
	optical_test_le16(data+444,0);
	optical_test_udf_tag(data,6,258,446);
	data=fixture->data+259*OPTICAL_TEST_BLOCK;
	optical_test_udf_tag(data,8,259,512);
	data=partition_block(fixture,0);
	long_ad(data+400,1,OPTICAL_TEST_BLOCK);
	optical_test_udf_tag(data,256,0,512);
	data=partition_block(fixture,2);
	size_t size=identifier(data,1,8,NULL,0);
	static const uint8_t name[]={16,0x6d,0x4b,0x8b,0xd5,0,0x2e,0,0x62,0,0x69,0,0x6e};
	size+=identifier(data+size,3,0,name,sizeof(name));
	static const uint8_t inline_name[]={8,'I','n','l','i','n','e','.','t','x','t'};
	size+=identifier(data+size,4,0,inline_name,sizeof(inline_name));
	static const uint8_t link_name[]={8,'l','i','n','k'};
	size+=identifier(data+size,5,0,link_name,sizeof(link_name));
	data=partition_block(fixture,1);
	inode(data,1,4,1,size,16);
	long_ad(data+176,2,(uint32_t)size);
	optical_test_udf_tag(data,261,1,192);
	data=partition_block(fixture,3);
	inode(data,3,5,0,5000,24);
	optical_test_le32(data+176,OPTICAL_TEST_BLOCK);
	optical_test_le32(data+180,10);
	optical_test_le32(data+184,0x80000000U|OPTICAL_TEST_BLOCK);
	optical_test_le32(data+192,0xc0000000U|OPTICAL_TEST_BLOCK);
	optical_test_le32(data+196,6);
	optical_test_udf_tag(data,261,3,200);
	data=partition_block(fixture,6);
	optical_test_le32(data+20,8);
	optical_test_le32(data+24,OPTICAL_TEST_BLOCK);
	optical_test_le32(data+28,12);
	optical_test_udf_tag(data,258,6,32);
	for(unsigned i=0;i<OPTICAL_TEST_BLOCK;i++){
		partition_block(fixture,10)[i]=optical_test_pattern(i);
		partition_block(fixture,12)[i]=optical_test_pattern(2*OPTICAL_TEST_BLOCK+i);
	}
	data=partition_block(fixture,4);
	inode(data,4,5,3,5,5);
	memcpy(data+176,"hello",5);
	optical_test_udf_tag(data,261,4,181);
	data=partition_block(fixture,5);
	static const uint8_t path[]={5,11,0,0,8,'I','n','l','i','n','e','.','t','x','t'};
	inode(data,5,12,3,sizeof(path),sizeof(path));
	memcpy(data+176,path,sizeof(path));
	optical_test_udf_tag(data,261,5,176+sizeof(path));
}
