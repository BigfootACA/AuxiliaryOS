// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "network-selftest"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<kernel/net/inet.h>
#include"network-selftest-private.h"

static uint16_t checksum_reference(
	const uint8_t*data,size_t length,uint32_t seed
){
	uint64_t sum=seed;

	for(size_t i=0;i<length;i++)
		sum+=(uint16_t)data[i]<<(i&1U?0:8);
	while(sum>>16)
		sum=(sum&0xffffU)+(sum>>16);
	return htons((uint16_t)~sum);
}

int network_selftest_checksum(void){
	static const uint8_t vector[]={0x00,0x01,0xf2,0x03,0xf4,0xf5,0xf6,0xf7};
	static const uint32_t seeds[]={0,1,0xffff,0xffffffff,0x12345678};
	static const size_t edges[]={
		256,511,512,1499,1500,1501,65534,65535,65536,131071,131072,131073,
	};
	uint8_t*data=malloc(131081);
	unsigned int checks=0;
	int failed=0;
	#define check(_condition,_message) do{ \
		checks++; \
		NETWORK_SELFTEST_CHECK(failed,_condition,_message); \
	}while(0)
	check(data!=NULL,"allocate checksum alignment and carry fixture");
	if(!data)
		return ENOMEM;
	check(ntohs(inet_checksum_finish(inet_checksum_partial(vector,sizeof(vector),0)))==0x220d,
		"match the RFC 1071 Internet checksum vector");
	check(inet_checksum_partial(NULL,99,0xffffffff)==0xffffffff&&
		inet_checksum_partial(data,0,0x12345678)==0x12345678,
		"retain the seed for absent or empty checksum data");
	for(size_t i=0;i<131081;i++)
		data[i]=(uint8_t)(i*37U+(i>>8)*13U);
	for(size_t offset=0;offset<8;offset++){
		for(size_t seed=0;seed<ARRAY_SIZE(seeds);seed++){
			for(size_t n=0;n<130+ARRAY_SIZE(edges);n++){
				size_t length=n<130?n:edges[n-130];
				uint32_t sum=inet_checksum_partial(data+offset,length,seeds[seed]);
				uint16_t expected=checksum_reference(
					data+offset,length,seeds[seed]
				);

				check(inet_checksum_finish(sum)==expected,
					"match bytewise checksum across alignment, length and seed carry");
				if(length>=128){
					sum=inet_checksum_partial(data+offset,128,seeds[seed]);
					sum=inet_checksum_partial(data+offset+128,length-128,sum);
					check(inet_checksum_finish(sum)==expected,
						"compose checksum fragments at an even boundary");
				}
			}
		}
	}
	memset(data,0xff,131081);
	for(size_t offset=0;offset<8;offset++)
		check(inet_checksum_finish(inet_checksum_partial(data+offset,131073,0xffffffff))==
			checksum_reference(data+offset,131073,0xffffffff),
			"retain end-around carries for long all-ones buffers");
	free(data);
	log_info("Internet checksum RAM self test done: %u checks, %d failures",checks,failed);
	#undef check
	return failed?EIO:0;
}
