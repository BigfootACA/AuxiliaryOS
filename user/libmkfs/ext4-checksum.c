/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"

uint32_t mkfs_ext4_crc32c(uint32_t crc,const void*data,size_t length){
	const uint8_t*bytes=data;
	while(length--){
		crc^=*bytes++;
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0x82f63b78U&(0U-(crc&1U)));
	}
	return crc;
}

uint16_t mkfs_ext4_crc16(uint16_t crc,const void*data,size_t length){
	const uint8_t*bytes=data;
	while(length--){
		crc^=*bytes++;
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0xa001U&(0U-(crc&1U)));
	}
	return crc;
}

uint32_t mkfs_ext4_inode_seed(uint32_t seed,uint32_t number,uint32_t generation){
	uint8_t value[4];
	put32(value,number);
	seed=mkfs_ext4_crc32c(seed,value,sizeof(value));
	put32(value,generation);
	return mkfs_ext4_crc32c(seed,value,sizeof(value));
}

uint16_t mkfs_ext4_group_checksum(const uint8_t uuid[16],bool metadata,
uint32_t group,const uint8_t*descriptor,size_t length){
	uint8_t value[4],zero[2]={0};
	uint32_t checksum;
	if(length<32)return 0;
	put32(value,group);
	if(!metadata){
		uint16_t crc=mkfs_ext4_crc16(0xffffU,uuid,16);
		crc=mkfs_ext4_crc16(crc,value,sizeof(value));
		crc=mkfs_ext4_crc16(crc,descriptor,30);
		if(length>32)crc=mkfs_ext4_crc16(crc,descriptor+32,length-32);
		return crc;
	}
	checksum=mkfs_ext4_crc32c(~0U,uuid,16);
	checksum=mkfs_ext4_crc32c(checksum,value,sizeof(value));
	checksum=mkfs_ext4_crc32c(checksum,descriptor,30);
	checksum=mkfs_ext4_crc32c(checksum,zero,sizeof(zero));
	if(length>32)checksum=mkfs_ext4_crc32c(checksum,descriptor+32,length-32);
	return (uint16_t)checksum;
}
