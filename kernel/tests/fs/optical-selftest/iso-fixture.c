/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical-test.h"

static void both16(uint8_t*data,uint16_t value){
	optical_test_le16(data,value);
	data[2]=(uint8_t)(value>>8);
	data[3]=(uint8_t)value;
}

static void both32(uint8_t*data,uint32_t value){
	optical_test_le32(data,value);
	for(unsigned i=0;i<4;i++)data[4+i]=(uint8_t)(value>>(24-i*8));
}

static size_t record(uint8_t*data,uint32_t block,uint32_t size,uint8_t flags,const uint8_t*name,size_t length){
	size_t bytes=33+length+!(length&1U);
	memzero(data,bytes);
	data[0]=(uint8_t)bytes;
	both32(data+2,block);
	both32(data+10,size);
	data[18]=124;
	data[19]=2;
	data[20]=29;
	data[21]=12;
	data[25]=flags;
	both16(data+28,1);
	data[32]=(uint8_t)length;
	memcpy(data+33,name,length);
	return bytes;
}

static void descriptor(optical_fixture*fixture,unsigned sector,uint8_t type,unsigned root,bool joliet){
	uint8_t*data=fixture->data+(size_t)sector*OPTICAL_TEST_BLOCK;
	data[0]=type;
	memcpy(data+1,"CD001",5);
	data[6]=1;
	if(type==255)return;
	both32(data+80,OPTICAL_TEST_BLOCKS);
	both16(data+128,OPTICAL_TEST_BLOCK);
	memset(data+40,' ',32);
	if(joliet){
		memcpy(data+88,"%/E",3);
		for(unsigned i=0;i<16;i++)data[40+i*2]=0;
		for(unsigned i=0;i<7;i++)data[41+i*2]=(uint8_t)"OPTICAL"[i];
	}else memcpy(data+40,"OPTICAL",7);
	uint8_t special=0;
	record(data+156,root,OPTICAL_TEST_BLOCK,2,&special,1);
}

void optical_test_iso(optical_fixture*fixture,bool joliet){
	memzero(fixture->data,fixture->size);
	descriptor(fixture,16,1,20,false);
	if(joliet)descriptor(fixture,17,2,21,true);
	descriptor(fixture,joliet?18:17,255,0,false);
	if(joliet){
		uint8_t special=0;
		size_t used=record(fixture->data+20*OPTICAL_TEST_BLOCK,20,OPTICAL_TEST_BLOCK,2,&special,1);
		special=1;
		record(fixture->data+20*OPTICAL_TEST_BLOCK+used,20,OPTICAL_TEST_BLOCK,2,&special,1);
	}
	uint8_t*directory=fixture->data+(joliet?21:20)*OPTICAL_TEST_BLOCK;
	uint8_t special=0;
	size_t offset=record(directory,joliet?21:20,OPTICAL_TEST_BLOCK,2,&special,1);
	special=1;
	offset+=record(directory+offset,joliet?21:20,OPTICAL_TEST_BLOCK,2,&special,1);
	static const uint8_t ascii[]="NORMAL.BIN;1";
	static const uint8_t unicode[]={0x6d,0x4b,0x8b,0xd5,0,0x2e,0,0x62,0,0x69,0,0x6e,0,0x3b,0,0x31};
	const uint8_t*name=joliet?unicode:ascii;
	size_t length=joliet?sizeof(unicode):sizeof(ascii)-1;
	offset+=record(directory+offset,23,OPTICAL_TEST_BLOCK,128,name,length);
	record(directory+offset,25,173,0,name,length);
	for(unsigned i=0;i<OPTICAL_TEST_BLOCK;i++)fixture->data[23*OPTICAL_TEST_BLOCK+i]=optical_test_pattern(i);
	for(unsigned i=0;i<173;i++)fixture->data[25*OPTICAL_TEST_BLOCK+i]=optical_test_pattern(OPTICAL_TEST_BLOCK+i);
}
