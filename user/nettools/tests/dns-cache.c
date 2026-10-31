/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<cJSON.h>
#include"../dnsd/dnsd.h"
#include"tests.h"

static void put16(uint8_t*at,uint16_t value){
	at[0]=(uint8_t)(value>>8);at[1]=(uint8_t)value;
}

static void put32(uint8_t*at,uint32_t value){
	at[0]=(uint8_t)(value>>24);at[1]=(uint8_t)(value>>16);
	at[2]=(uint8_t)(value>>8);at[3]=(uint8_t)value;
}

static int build_answer(const char*name,uint32_t ttl,uint8_t*answer,
	size_t capacity,size_t*length){
	uint8_t query[512];
	dns_local_record record;
	cJSON data;
	size_t query_length=0;
	memset(&data,0,sizeof(data));
	data.type=cJSON_Object;
	cJSON_AddStringToObject(&data,"address","192.0.2.7");
	record=(dns_local_record){.name=name,.type=DNS_TYPE_A,
		.class_=DNS_CLASS_IN,.ttl=ttl,.data=&data,.source="static"};
	if(dns_wire_query(name,DNS_TYPE_A,DNS_CLASS_IN,0x4242,query,
	   sizeof(query),&query_length))return -1;
	return dns_wire_answer(query,query_length,&record,1,0,answer,capacity,
		length);
}

static int build_negative(const char*name,uint32_t ttl,uint8_t*answer,
	size_t capacity,size_t*length){
	uint8_t query[512],*at,*rdlength_at;
	size_t query_length=0,encoded=0,rdlength;
	if(dns_wire_query(name,DNS_TYPE_A,DNS_CLASS_IN,0x4343,query,
	   sizeof(query),&query_length))return -1;
	if(query_length+96>capacity)return -1;
	memcpy(answer,query,query_length);
	put16(answer+2,0x8183);
	put16(answer+4,1);
	put16(answer+6,0);
	put16(answer+8,1);
	put16(answer+10,0);
	at=answer+query_length;
	*at++=0xc0;*at++=0x0c;
	put16(at,DNS_TYPE_SOA);at+=2;
	put16(at,DNS_CLASS_IN);at+=2;
	put32(at,ttl);at+=4;
	rdlength_at=at;at+=2;
	if(dns_wire_encode_name("ns.example",at,capacity-(size_t)(at-answer),
	   &encoded))return -1;
	at+=encoded;
	if(dns_wire_encode_name("admin.example",at,capacity-(size_t)(at-answer),
	   &encoded))return -1;
	at+=encoded;
	put32(at,1);at+=4;
	put32(at,2);at+=4;
	put32(at,3);at+=4;
	put32(at,4);at+=4;
	put32(at,ttl);at+=4;
	rdlength=(size_t)(at-rdlength_at-2);
	if(rdlength>UINT16_MAX)return -1;
	put16(rdlength_at,(uint16_t)rdlength);
	*length=(size_t)(at-answer);
	return 0;
}

static void init_cache(dnsd*d,size_t entries){
	memset(d,0,sizeof(*d));
	d->max_entries=entries;
	d->max_ttl=3600;
	d->max_negative_ttl=60;
}

int test_dns_cache(void){
	static dnsd d;
	uint8_t packet[1024],out[1024];
	size_t length=0,out_length=0;
	bool negative=false;
	uint32_t ttl=0;
	struct test_result r={0};
	init_cache(&d,4);
	test_check(&r,build_answer("cache.test",60,packet,sizeof(packet),
		&length)==0&&dnsd_cache_store(&d,"cache.test",DNS_TYPE_A,
		DNS_CLASS_IN,7,9,packet,length,net_now_ms())==0&&d.ncache==1,
		"store a positive answer");
	test_check(&r,dnsd_cache_lookup(&d,"CACHE.TEST",DNS_TYPE_A,DNS_CLASS_IN,
		7,9,out,sizeof(out),&out_length)==0&&d.hits==1,
		"look up a cached name case-insensitively");
	test_check(&r,dnsd_cache_lookup(&d,"cache.test",DNS_TYPE_A,DNS_CLASS_IN,
		8,9,out,sizeof(out),&out_length)==ENOENT,
		"keep cache scopes separate");
	test_check(&r,dnsd_cache_lookup(&d,"cache.test",DNS_TYPE_A,DNS_CLASS_IN,
		7,10,out,sizeof(out),&out_length)==ENOENT,
		"reject a cached answer from an old generation");
	test_check(&r,build_answer("zero.test",0,packet,sizeof(packet),&length)==0&&
		dnsd_cache_store(&d,"zero.test",DNS_TYPE_A,DNS_CLASS_IN,7,9,packet,
		length,net_now_ms())==ENODATA,"do not cache a zero-TTL answer");
	test_check(&r,build_negative("missing.test",30,packet,sizeof(packet),
		&length)==0&&dns_wire_ttl(packet,length,&negative,&ttl)==0&&
		negative&&ttl==30,"derive a negative TTL from SOA");
	test_check(&r,dnsd_cache_store(&d,"missing.test",DNS_TYPE_A,DNS_CLASS_IN,
		7,9,packet,length,net_now_ms())==0&&
		dnsd_cache_lookup(&d,"missing.test",DNS_TYPE_A,DNS_CLASS_IN,7,9,
		out,sizeof(out),&out_length)==0,
		"cache an SOA negative answer");
	test_check(&r,dnsd_cache_flush(&d,"cache.test",NULL)==1&&d.ncache==1,
		"flush one cached name");
	init_cache(&d,2);
	for(unsigned i=0;i<3;i++){
		char name[32];
		snprintf(name,sizeof(name),"lru%u.test",i);
		test_check(&r,build_answer(name,60,packet,sizeof(packet),&length)==0&&
			dnsd_cache_store(&d,name,DNS_TYPE_A,DNS_CLASS_IN,1,1,packet,
			length,net_now_ms())==0,"store an LRU cache entry");
	}
	test_check(&r,d.ncache==2,"bound the cache entry count");
	dnsd_cache_clear(&d);
	test_check(&r,d.ncache==0&&d.cache_bytes==0,"clear the cache");
	return (int)r.failed;
}
