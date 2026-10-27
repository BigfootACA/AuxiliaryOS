/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<crc.h>
#include<stdint.h>
#include"upstream/C/7zCrc.h"

UInt32 g_CrcTable[256];

void Z7_FASTCALL CrcGenerateTable(void){
	for(UInt32 i=0;i<ARRAY_SIZE(g_CrcTable);i++){
		UInt32 value=i;
		for(unsigned bit=0;bit<8;bit++)
			value=(value>>1)^(0xedb88320U&(0U-(value&1)));
		g_CrcTable[i]=value;
	}
}

UInt32 Z7_FASTCALL CrcUpdate(UInt32 crc,const void*data,size_t size){
	if(!size)return crc;
	return crc32_update(crc^CRC_INIT_VAL,data,size)^CRC_INIT_VAL;
}

UInt32 Z7_FASTCALL CrcCalc(const void*data,size_t size){
	return crc32(data,size);
}
